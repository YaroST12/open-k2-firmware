# QR share

The K2 shows a record (a boot report, a saved cable, the source capabilities, a charger report card) as one or more QR codes
that a phone can scan and a host tool can decode back into the record, with no USB link and no Wi-Fi. This file is the frame
format and the record schemas. Code: `include/k2/ui/qrshare.hpp` (frame, base45, CRC, parser), `include/k2/ui/qrview.hpp` (layout and
drawing), `include/k2/ui/qr.hpp` (the symbol generator).

Updated 2026-12-13: prose pass

## Text form

Every QR symbol carries one ASCII line, alphanumeric mode (the 45-character QR set):

    K2:<tag><schema>:<base45 of the frame>

`<tag>` is the record type (below), `<schema>` its version as 1 to 3 decimal digits. The prefix is readable in any scanner app,
and a part can be pasted into a text box as it is.

## Frame (before base45), little endian

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | magic `'K'`, `'2'` |
| 2 | 1 | type (below) |
| 3 | 1 | schema (record version) |
| 4 | 1 | index: part number, 0 based |
| 5 | 1 | count: parts in the record, 1 to 4 |
| 6 | 2 | record_len: bytes in the whole record |
| 8 | 4 | record_crc: CRC-32 (zlib, poly 0xEDB88320) of the whole record |
| 12 | n | payload: this part's slice of the record |
| 12 + n | 4 | frame_crc: CRC-32 of everything before it |

Slices are equal: with `S = ceil(record_len / count)`, part `i` carries bytes `[i*S, min((i+1)*S, record_len))`. A reader
can therefore check a part's length from `(record_len, count, index)` and join the parts in any order; parts of one record
share type, schema, count, record_len and record_crc, so parts of different records never mix. A record is at most 1320 bytes
and at most 4 parts; one part carries at most 330 payload bytes, which keeps every part within QR version 12 (level L) at 3 px
per module with one text line under the box.

## Types

| Type | Tag | Record |
|---|---|---|
| 1 | BI | boot info: the K2B1 text (`k2/core/bootinfo.hpp`), ASCII |
| 2 | EMK | saved cable |
| 3 | PDC | source capabilities |
| 4 | CARD | charger report card |
| 5 | ID | firmware identity: `fw=1.0 g=<git> p=<proto>` |
| 6 | LOG | the newest K2LOG entries, binary (see Log record) |
| 7 | LOOP | the HID-cable loop probe result, binary (see Loop probe record) |
| 9 | PDS | a PD Spec run, compact binary (see PD Spec record) |

Bit 7 of the type byte (`0x80`, `kPackedFlag`) is the **LZ4 flag**: the record is an LZ4 block (`k2/core/lz.hpp`), not the raw
bytes. The part's `record_len` and `record_crc` are those of the packed block, so a reader assembles the parts first and inflates
once. A frame without the flag is the record as built, so every record made before the flag stays valid. The tag is the same
with or without it. The K2 never inflates (the decoder is on the host); it packs only when the block is at most 75 % of the
record (`qrshare::pack()`), which is decided per record, so a small or dense record goes out plain.

## Record schemas

Schema numbers: 1 for every type as laid out below; the card and the e-marker (cable) record are additionally sent as
**schema 2**, the bit-packed form below, which is what their K2 data frames (`K2:CARD2:...`, `K2:EMK2:...`) and their version '2'
links carry. A reader takes both: `tools/k2_qr.py` expands a schema 2 CARD/EMK frame back to the schema 1 record and decodes it
as before. Builders: `include/k2/ui/qrshare_records.hpp` (pure code, `tests/test_qrshare_records.cpp`). The payloads
reuse the serialisers the firmware already has, so an import on the K2 can call the parsers that exist.

| Type | Layout (little endian) | Size |
|---|---|---|
| BI | the `K2B1` text of `k2/core/bootinfo.hpp`, ASCII: `K2B1 fw=1.0 g=<git[-dirty]> p=<proto> t=<uptime> ...` | about 170 B |
| EMK | schema 1: `flags` u8 (bit0: a quirk block follows), `name[24]` (the user's name, NUL padded), the 66-byte e-marker record (`k2/pd/emrec.hpp`), then the quirk block (`k2/pd/emk_quirk.hpp` `encode()`) when bit0 is set (a saved cable's rows; for the cable on the port, the answers of its full read, `k2/pd/emk_full.hpp`). Schema 2: the bit-packed record below | 91 B plain, at most 510 B as schema 1; 44 B to 189 B as schema 2 |
| PDC | `num_pdos` u8, `flags` u8 (bit0 EPR caps, bit1 EPR chunks incomplete), `spec_rev` u8 (1 PD 2.0, 2 PD 3.x), `active_cc` u8 (0 none, 1 CC1, 2 CC2), raw message header u16, then `num_pdos` raw PDO words u32 by position (an unused slot is 0) | 6 + 4 per PDO, at most 50 B |
| CARD | schema 1: the report card as the store keeps it (`k2/chargertest/report_card.hpp` `encode_card()`: 0xA6, type, payload length, 0, the payload, CRC-16; card format 8). Schema 2: the bit-packed record below | 204 B as schema 1 (formats 3 to 7: 150 to 198 B); 68 to 188 B as schema 2 |
| ID | ASCII `fw=<version> g=<git, -dirty when dirty> p=<remote proto>`, the strings PING answers | at most 64 B |
| LOG | `git_len` u8, the git string, `flags` u8 (bit0: older entries were dropped), `base_ms` u32 (uptime of the entry before the first one), `now_ms` u32 (uptime when the record was made), then whole log entries to the end | 10 + git + entries, at most 510 B |
| LOOP | the loop probe record, version 1 (`k2/loopprobe/loop_probe.hpp` `encode()`, layout under "Loop probe record") | 399 B, two parts |

### Schema 2: the bit-packed card and e-marker record

The two big kinds have a second, bit-packed schema: an LSB-first bit stream, varint = 7 value bits + 1 continuation bit. It drops
what the schema 1 layout repeats or reserves (the unused group and range slots, the e-marker record's 24 reserved zero bytes) and
keeps the v1 card's CRC-16 at the end, so the integrity check is unchanged; every field is at most as wide as in schema 1, so
packing in place never grows the record. The full layout is the comment at the top of `include/k2/ui/qrshare_records.hpp`
(`pack_v2`), with host twins `expand_card_v2` / `expand_emk_v2` in `tools/k2_qr.py` and in `docs/site/r/card.js` (the results
page). Summary:

- **Card v2** (replaces the 204 B schema 1 record). Fields in order:
  - schema u8 = 2; `fp` u32, `vid` u16, `pid` u16.
  - varint `card_no`, `runs`, `boots`, `uptime_s`; `fw` u32; varint `handover_ds`.
  - `spec_rev` u2, `num_pdos` u4, `handover` u3, `state` u4, `reason` u6; `n_ranges` u3, `ev_flags` u8.
  - `name_len` u5 (at most 20) and the name as u7 chars; `pdp_w` u8, `name_auto` u1, `pd_ma50` u7.
  - 12 group results: verdict u2, reason u6, detail u6, has_max u1 [+ max_dv u9], has_fail u1 [+ fail_dv u9].
  - `n_ranges` ranges: alg u5, pos u8, lo_dv u9, hi_dv u9, max_dv u9, fail_dv u9, ma50 u7.
  - 3 EPR slots: dv code u2 (0 none, 1 = 280, 2 = 360, 3 = 480), then a group result.
  - `cable_present` u1 [+ varint seq, vid u16, pid u16, max_mv u16, max_ma u16, kind code u3 (0 = 0, 1 = 1, 2 = 2, 3 = 4, 4 = 0xFF), flags u8, resumed u8, src_flags u8].
  - `n_ufcs` u3 and its modes (lo_dv u8, hi_dv u9, ma50 u7).
  - varint times [+ last_boots u16, last_uptime_s u24 when times > 1].
  - varint rebalanced (v8: the source's mid-run re-balance count, 0 on a format-7 record).
  - crc16 u16 of the v1 record.
  - The `reason` u6 fields hold the `ct::Reason` index (6 bits, so up to 64 codes). 45 are defined, 0..44, listed in the REASONS table of `tools/report_card.py`.
    - 42 = "withdrawn by source": a row the source's mid-run re-announce dropped (pattern `budget-reannounce-mid-run`).
    - 43 = "wrong voltage on 5V contract": a granted 5 V contract (PS_RDY at PDO 1) held at another voltage on VBUS when the attach wait ran out (pattern `shared-bus-split`).
    - 44 = "needs load": a programmable level the source accepted and dropped at no load, a skip (pattern `pps-off-at-no-load`).
- **E-marker v2** (replaces 91 + 3 + 52 per quirk row B): schema u8 = 2; `name_len` u5 (at most 24) and the name as u7 chars;
  flags u8; the e-marker record: `name_len` u5 (at most 20) and its name as u7 chars, `spec_rev` u2, five VDOs u32, checksum u8;
  `has_quirks` u1 [+ flags u2, unmatched u2, count u4, then per row: sop u2, kind u2, nreq u2, nrep u3, mask_is_standard u1,
  hdr_val u32, hdr_mask u32 when the mask is not the standard SVDM one, nreq x (req_val u32, req_mask u32), nrep x rep u32)].

Measured on the golden vectors and the captured cards: a format-8 card is 68 to 109 B as schema 2 (the synthetic all-limits worst
case 188 B) against 204 B as schema 1; the 8-row quirk cable is 189 B as schema 2 against 510 B raw and 239 B LZ4 as schema 1.

### Card format 11: the Deep block

A Deep run knows more than the 250 B card holds: which of the 27 PD spec checks passed, failed or were skipped and why, how far the
SVOOC ceiling stage got, and how every PPS / AVS sweep's error ran across its range. Format 11 carries that as one more
bit-packed blob, only on a Deep card (level byte 2), behind presence bits so a card without it is byte for byte what format 10
made. The layout is the comment at the top of `include/k2/chargertest/report_card_deep.hpp` (pure, host-tested by
`tests/test_report_card_deep.cpp`); twins: `decode_deep` in `tools/report_card.py` and `docs/site/r/deep.js`.

- **In the link.** The schema 2 stream gets, after the level byte and only when the level byte is 2: a presence bit, then the block
  length in bits (u12) and that many bits. The CRC-16 and the padding follow as before. A reader takes the block when at least 24
  bits remain after the level byte (a CRC and its padding are at most 23). The block is written only if the whole blob fits, so a
  link never carries half of it.
- **The CRC.** It is the v1 record's CRC, which covers the format byte (33). A format-10 firmware's links carry a CRC over format
  10 (or 11) while the readers write the current format, so a reader that fails the check retries with each older format byte
  from 10 up in the CRC; a flipped bit fails them all. (`tools/k2_qr.py`, `docs/site/r/card.js`.) Older formats, and every schema 1 record, decode as before.
- **The blob.** `u16 nbits` then the bits, LSB first. Header 6 bits (has spec, has SVOOC, one bit per range slot). SVOOC, 37 bits:
  end u3, abort reason u4, asks u3, ceiling current u8 (100 mA), highest voltage u9 (100 mV), stopped-after u10 (100 ms). Spec: end u3,
  reason u6, unconfirmed u1, cell count u5 (= 27), then per check a verdict u3; a skip adds its reason u4; a pass, fail or unverified
  adds the worst value s13 (quantised, saturating at +-4094, -4096 = never seen); a fail adds the fail count u8 and the two bytes
  of the "At" transition. Each set range: first setpoint u9 (100 mV), points u10 (100 mV apart), scale u3, then 32 buckets (fewer
  when the range has fewer points) of 16 bits: mean s8 (-128 = no point there), down u4 and up u4, the distances of the bucket's
  minimum and maximum from the mean, in units of E = 2^scale mV (rounded outward, so the band always covers the data). The scale is the
  smallest that keeps every bucket in range, so a clean sweep reads to 1 mV and a wild one to a coarser step; the page shows it
  ("error to 4 mV"). A PPS sweep split at 5 V is stitched in setpoint order.
- **Size.** Each full range is 534 bits (67 B); the worst format 11 blob (every check failing, four full sweeps) is 3274 bits =
  412 B with its length (the docs said 3273 before; the tables now use the true count). The worst packed Deep card is 616 B; `kMaxCardDeepV11` = 653 B (static assert) is the largest a format 11 block needed: 921
  characters, 8 under 929. So 32 buckets per range is the count that fits one code with every check failing, and every Deep
  card gets the same count. Three int8 per bucket (mean, min, max) do not fit at 32: four such ranges are about 4297 bits
  (540 B) with the spec and ceiling blocks, over the cap, and about 21 buckets is the most that would fit; hence an int8 mean plus
  two u4 spreads at an adaptive step, which keeps 32. The spreads are coarser than the mean once the scale is above 1 mV.
### Card format 12: the Xiaomi section

Format 12 lets a card of any level carry a block, and adds the **Xiaomi section** at the block's tail. The section is present when bits are left after the sweeps (a format 11 block ends there).
- Chain u5 (`mi_unlock` chain code: 2 no answer, 4..13 stalled, 20 verified, 21 done via 020A), modes u3 (at most 4), then per mode in plan order:
  - the PDO before the chain u32 (0 = a new PDO, 0xFFFFFFFF = not known, a resumed run);
  - the PDO after u32;
  - the level asked: mv u9 (100 mV) and ma u7 (50 mA);
  - the row's verdict u3 and reason u6.
  - A mode takes 89 bits.
- A source that never listed SVID 0x2717 gets no section, so an ordinary Medium card carries no block.
- A Medium or Light card with a block writes its level byte as 0, so the block has its place behind it.
- The worst blob (format 11's worst plus four modes) is 3638 bits = 457 B.
- A block that would push the packed record past `kMaxCardDeepV2` (659 B, one code) is left out whole. A worst Deep card with four Xiaomi modes sheds its block in the link, and the K2 keeps it.
- The steps block rides after the Deep block only when both still fit one code; otherwise the steps are left out whole. Whatever is left out (`records::LeftOut`) is logged on open (`[SHARE] card N: steps left out, needs X bits, one code holds 5272`, the same for the Deep block), the link caption reads `Scan: results w/o steps` (`w/o Deep data`, `w/o Deep, steps`) and the text view (long OK) adds `Steps left out. Too big`. A link of QR version 21 has no room for the caption: then only the text view and the log say it. A card shared while the scratch arena is held goes out without both (log `[SHARE] card without its Deep block and steps: scratch held by ...`): caption `Scan: results w/o Deep, steps`, text view `Deep data and steps left out. Busy`.
- The card record itself carries no Xiaomi row.
- Readers: `tools/report_card.py` (`deep.xiaomi`), `tools/charger_summary.py` (a Xiaomi line with each mode "Mi 55W: before → after ✓"), `docs/site/r/deep.js` / `card.js` (a "Xiaomi" section).
- The store's repeat check also compares the Xiaomi sections, so a re-run with other modes is a new save.

### Card format 13: each range's spec word

Format 13 (2026-11-19, results layout B) lets the spec part carry each PPS / AVS range's own verdicts.
- The cell count u5 reads 28 (form 28) instead of 27. The 27 cells follow as before.
- Then come the range count u3 and the grid's split (PPS u1, AVS u1: the merged block the K2's Results grid left to the range lines).
- Then per range, 42 bits: its APDO position u4, avs u1, tone u2 (none, pass, caution, fail), group u2 (level, timing, shape) and 11 slot verdicts u3 (`specsec::kApdoPps` / `kApdoAvs`; an AVS range's 3 unused slots read pending).
- A run with no range measured keeps form 27, the format 12 layout.
- The worst blob is 3811 bits = 479 B.
- Readers:
  - `tools/report_card.py` (`spec.split`, `spec.ranges` with pos, kind, tone, word and cells).
  - `docs/site/r/deep.js` (the same keys).
  - `card.js` (one "PPS PDO #5" row per range in "PD spec check", with the split block's failures moved to it).
- A format 12 reader cannot read the card: a version '2' link fails its CRC there, and a version '1' record reads as newer.
- Golden block: `tests/fixtures/deep_form28.hex` (`test_report_card_deep`).

### Card format 15: the PDO order cell

Format 15 (2026-11-28) adds the 28th spec cell, `pdo_order` (`docs/features/PD_SPEC_CHECK.md`, "PDO order"), coded as the other cells. The cell
count u5 picks the form: 27 = 27 cells, 28 = 27 cells + ranges (formats 11 to 14), 29 = 28 cells, 30 = 28 cells + ranges. A failed or
noted cell's worst value is the finding bits, its where the PDO position and the source revision. The worst blob is 3853 bits = 484 B
(`kMaxBits`, `kMaxBlob`). Forms 27 and 28 still read, with `pdo_order` absent. Readers: `tools/report_card.py`, `docs/site/r/deep.js`
(`orderText`) and `card.js` (the failed row reads "AVS after PPS at PDO 5, rev 3.2"), `tools/charger_summary.py`. Golden blocks:
`tests/fixtures/deep_form30.hex`; the format 14 link stays in `tests/fixtures/qrshare_v14.tsv`.

### Card format 16: the caps power rule cells

Format 16 (2026-11-28) adds the four caps power rule cells (`pdp_fixed`, `pdp_avs`, `pdp_pps`, `pdp_epr`; `docs/features/PD_SPEC_CHECK.md`,
"Caps power rules"). The u5 form ran out, so form 31 (`kSpecFormExt`) is followed by the cell count u6 and the ranges bit u1; a longer
check list needs no new form. In form 31 a noted (unverified) cell of a check that reads in words (the PDO order, the caps rules) keeps
its place bytes a u8 and b u8 too, so a note names its PDO and the value it wants. A failed caps cell reads "15-20V want 5A at PDO 7".
The worst blob is 4020 bits = 505 B. Forms 27 to 30 still read. Readers: `tools/report_card.py`, `docs/site/r/deep.js` (`capsText`),
`card.js`, `tools/charger_summary.py`. Golden block: `tests/fixtures/deep_form31.hex`; the format 15 link stays in
`tests/fixtures/qrshare_v15.tsv`.
 in the same ring record (a Deep record is about 672 to
  692 B: two per flash sector against seven for a plain card). The 12 newest blocks are kept; an older card is carried forward without
  its block (`maintain()`), and a save retries without the block when the ring is full, so a block never costs a card. The remote
  card read (`GET`) stays the 250 B payload; CARDS op 7 reads the Deep block in 48 B chunks (`k2_remote.py cards deep <id>`). The sweep data is taken at run end, while it is still in RAM. `render_json(card, deep, out)`
  (`report_card_json.hpp`) appends `"deep":"<base64url of the blob>"` for the export path that holds the block; the one-argument overload is unchanged.
- **The page** (`docs/site/r/`) adds a "Deep run details" section after the protocol sections. It shows:
  - the spec summary: pass / fail / skip counts, each failing check with its worst value and where, the unverified checks, the skip reasons;
  - the SVOOC ceiling;
  - per swept range, a graph of the mean error with its min..max band and the two limit lines (+-100 mV green, +-300 mV amber, the Running view's limits), with the setpoint span, the error band, the bucket with the largest mean, and the resolution as rows.
  - A block the page cannot read gives "Not shown" with the reason, and the rest of the card stays as it was.
  - The graph is SVG built through the DOM, because the page's content security policy has no inline script.

### Log record

Every `K2LOG` call (`include/k2/core/log.hpp`) is already an id plus arguments: the message ids are append-only in `tools/logdb.json`,
so the map of a firmware version is that file at its git commit. `usb::log_packed()` also pushes each call into a binary ring
(`include/k2/core/binlog.hpp`, 1 KB in RAM, `usb::log_bin()` reads it), one entry per call:

    len u8 | dt varint | id varint | args...

- `len`: bytes after it (at most 63).
- `dt`: ms since the previous entry (32 bit wrap safe); `base_ms` in the record head plus the sum of the `dt`s is the uptime.
- `id`: the message id.
- args, in the order of the format string, by the argument's kind (2 bits per argument in the call signature, which the host
  reads from the format string of that id): signed = zigzag varint, unsigned (`%u`, `%x`) = varint, string = length byte plus up
  to 28 bytes. An argument takes the room it needs; when the next one does not fit the 63 bytes, the entry stops before it.

The ring drops whole oldest entries; the record carries the newest ones that fit 659 bytes (one link code's worth: two K2 data frames), oldest first, and `older` says
whether anything before them was left out. A typical entry is 6 to 12 bytes, against about 60 for the text line.

Plain text lines written through `usb::log` / `log_fmt` (a few in `fusb302`, `fault`, `dfu`) have no id and are not in the ring;
they stay in the text ring (`k2_remote.py log`, now 2 KB) and on the HID channel. This is deliberate.

    python3 tools/k2_qr.py decode --lines 'K2:LOG1:...'
    t=+120ms [BOOT] OK
    t=+125ms [BBSTORE] entries=3 used=672 free=5376

The host finds the map by the git string in the record head: `git show <hash>:tools/logdb.json` first, the working tree's file
with a warning on stderr when the commit is unknown or the build was `-dirty`. Ids the map does not know print as `msg#<id>`.

## Compression

Question: does a compressor pay for a 330 B QR part? Candidates measured on real payloads (the golden vectors plus a
1 KB and two 500 B captures of the log ring), bytes after compression:

| Payload | Raw | LZ4 | deflate (reference) | heatshrink (w8 l4) |
|---|---|---|---|---|
| boot info | 173 | 174 | 136 | 168 |
| identity | 26 | 28 | 28 | 29 |
| EMK plain | 91 | 56 | 45 | 47 |
| EMK with 8 quirk rows | 510 | 239 | 171 | 190 |
| PDC SPR | 26 | 28 | 29 | 29 |
| PDC EPR | 46 | 44 | 44 | 45 |
| card (format 5, 184 B; format 8 measured only with LZ4: 204 B to 109 B) | 184 | 107 | 86 | 94 |
| log, 1024 B ring | 1023 | 580 | 454 | 504 |
| log, 510 B record | 499 | 260 | 220 | 217 |
| log, 1024 B ring (second capture) | 1013 | 445 | 327 | 358 |

Decision: **LZ4 behind the frame flag, per record, only when it saves at least 25 %.**
- The K2 already links an LZ4 block coder (`k2/core/lz.hpp`, used by the Black Box store), so no library flash is added.
- The host inflater is 25 lines of Python (`tools/k2_qr.py`, no new pip dependency).
- Alternatives:
  - deflate is the reference ceiling, 15 to 30 % smaller than LZ4 on the large records. The K2 has no deflate encoder and would need a vendored one.
  - heatshrink lands within 10 to 25 % of deflate (and beats it on one log capture). It is another vendored library, its flash would go over the text headroom, and it saves only about 20 to 60 B over LZ4 on a payload that already fits.
  - tamp was not adopted for the same reason.
- Domain encoding does most of the work already. The log record's ids, varints and zigzag arguments shrink the log before any compressor sees it, and the e-marker record is a binary struct.
- Small records (boot info, identity, PDC) stay plain, because LZ4 does not pay there and the 75 % rule keeps them so.
- Two records pack:
  - The EMK record with quirks: 510 to 239 B. Two parts of 415 characters become one of 391, and QR version 11 becomes 10.
  - The card (format 8): 204 to 109 B, 338 to 197 characters, QR version 10 to 7. The format 5 card was 184 to 107 B, 309 to 194 characters.
- Golden vectors with the flag: `emk_rows_lz`, `card_lz` in `tests/fixtures/qrshare.tsv`.

### Loop probe record

The result of the HID-cable loop probe (`docs/features/LOOP_PROBE.md`), the same bytes the K2 keeps in `/lp/last.rec` behind an 8-byte
file head (`LPR`, version, length u16, CRC-16/CCITT-FALSE u16). Raw readings only, little endian, exactly 399 bytes:

| Field | Layout |
|---|---|
| head | `version` u8 (1), `flags` u8 (bit0: in progress, the CC step had started), `fw[30]` (NUL padded), `start_ms` u32 (uptime at START) |
| steps | 5 x (`status` u8: 0 not run, 1 done, 2 skipped, 3 aborted, 4 interrupted; `why` u8; `t_ms` u32 from start; `dur_ms` u16), in the order Baseline, Drop, D+/D-, E-marker, CC |
| baseline | `n` u8, then avg/min/max i16 of VBUS mV, IBUS mA, aux mV, D+ mV, D- mV, CC1 mV, CC2 mV; HID port at start and end (`bits` u8, `frame` u16, `resets` u16); `active_cc` u8, link flags u8, guard u8, BC_LVL u8 |
| drop | `n` u8, 8 x (`load` u8, samples u8, VBUS avg/min/max i16, IBUS avg/min/max i16, aux i16) |
| D+/D- | `n` u8, 6 x (`drive` u8 = D+ level << 4 \| D- level, bus D+ mV i16, bus D- mV i16, HID bits u8, VBUS max mV i16); `pull_method` u8, `n` u8, 2 x (`on` u8, bus D+ mV i16, bus D- mV i16, HID bits u8) |
| e-marker | `valid` u8, `num_vdos` u8, 6 x VDO u32, `seq` u16, `read_mode` u8 |
| CC | `refusal` u8, `switches0` u8 as found, CC switch pins u8, `flags` u8 (bit0 restored, bit1 VBUS abort, bit2 disturbed), `n` u8, 5 x (`cfg` u8: 0x80 as found, 1 Rd CC1 only, 2 Rd CC2 only, 0 none; CC1 u16 and CC2 u16 in 12-bit ADC counts; BC_LVL u8: bits 1:0 CC1, 3:2 CC2, bit4 valid; VBUS mV u16) |

Unpacked it is two parts. The share view packs it like any record when LZ4 saves a quarter: a run with skipped steps and empty
rows does (the host fixture of `tests/test_ui_loop_probe.cpp` packs 399 to 203 B, one part), a run of varied readings may not.
The LZ4 flag in the type byte tells the decoder either way. `tools/k2_qr.py decode --json` prints every
field with its unit in the key name (`tools/loop_probe_rec.py`, the same decoder `k2_remote.py loop-probe` uses on the file).

### PD Spec record

One Tools > PD Spec run (`docs/features/PD_SPEC_CHECK.md`), schema 1. Long OK on the Results page opens the share view. Since version 7 the
record is the same bytes the card keeps as its PD Spec section (`include/k2/chargertest/spec_record.hpp`, `rec::write` from the engine:
`specsec::rec_from_engine`), less the provenance. Little endian.

**Version 7**

| Field | Layout |
|---|---|
| head (13 B) | `ver` u8 (7), `end` u8 (bits 6:0 how the run ended: 0 not run, 1 done, 2 cancelled, 3 fault, 4 refused; bit 7 the return to 5 V was not confirmed), `why` u8 (the stop or start refusal code), `families` u16 (the family mask, bit 15 = the new form), `cable` u8 (0 unset, 1 off, 2 3 A, 3 5 A, 4 EPR, 5 vendor), `cable_ma50` u8, `cable_mv1000` u8, `rev` u8 (the PD revision heard, major << 4 \| minor; 0 not heard), `notes` u8, `flags` u8 (bit 0 provenance follows, bit 1 matrix follows, bit 2 probe lists follow), `seq` u16 (the card store's order; 0 in a link record) |
| ids | `nid` u8 (the writer's id count / 8, rounded up: 7 for 51 checks; a reader takes up to 32, every u8 id), then `nid` bytes of presence bits: bit i = the record holds check id i (the wire id, `docs/features/PD_SPEC_CHECK.md` "Keys and ids"). A pending check is left out. |
| column kinds (3 B) | the kind of PDO 1..11, 2 bits each from bit 0: 0 none, 1 fixed, 2 PPS, 3 AVS (from PDO 8 on: EPR AVS) |
| provenance (30 B) | when `flags` bit 0: the run's build and cable (the card's section only) |
| cell, per present id, in id order | `code` u8 (verdict \| skip reason << 3; 0 pending, 1 pass, 2 fail, 3 skip, 4 unverified). A skipped cell ends here. Else `fails` (LEB128 of the engine's u16 count), `fields` u8 (bit 0 value, 1 lo, 2 hi, 3 count, 4 a, 5 b; bits 7:6 = k > 0: lo and hi are the check's k-th common limit, bits 1 and 2 clear), then each present field: value, lo, hi as zigzag LEB128 of the i16 (quantized: us in 100 us, mV in 10 mV, ms; 32767 = never seen / open side), count as LEB128, a and b as u8 |
| probe lists | when `flags` bit 2: `len` u8 (the bytes after it), `nt` u4 \| `ns` u4 << 4, the toggle windows dropped u8, the spans dropped u8; `nt` toggle windows of 11 B (APDO u4 \| phase u3 << 4: 0 not revisited, 1 toggling, 2 stuck high, 3 stuck low, 4 quiet; flags u8: 1 a 20 mV level, 2 zoomed, 4 revisited, 8 AVS; `lo`, `hi`, `at` mV u16; size in 10 mV u8; trend in 10 mV i8; looks u4 \| off u4 << 4; size, trend and the counts saturated), then `ns` up/down spans of 7 B (APDO u4 \| AVS << 4; `lo`, `hi` mV u16; down minus up in 10 mV i8; levels u8). A reader skips the rest of `len`. Before the matrix, so a reader that skips a newer writer's cells finds them |
| matrix | when `flags` bit 1: rows = the present checks that take columns and were measured (pass, fail, unverified), in id order; per row 2 bits (0 n/a, 1 pass, 2 fail, 3 skip) for each column whose kind the row takes, from bit 0; the last byte padded |

The common limits (`spec_record.hpp` `kCommonLimits`: the limit a check is judged against on most sources, up to three per check) are
listed for the host decoders in `tools/pdspec_limits.tsv` (written and checked by `tests/test_spec_record.cpp`). A reader skips a
cell of an id it does not know (its bytes are self-delimiting) but stops reading the matrix there: its rows come after. The run column
of the matrix (checks not tied to a PDO) is the cell's own verdict.

Sizes (`tests/test_spec_record.cpp`, `tests/test_pdspec_engine.cpp`):
- A fake run over 5 fixed levels, PPS, EPR 28 V and EPR AVS is 462 B (32 of 46 limits by index).
- A dense run with every check measured, two-byte values, n and fails and an 11-PDO matrix is 869 B (778 B before the probes P25..T70, 630 B before the pass-shape checks P15..E65).
- The all-wide worst is 1433 B (1463 B with the provenance). The probe lists add up to 148 B.
- A dense check costs about 11 B. Since the pass-shape checks, a dense run is past one code's 659 B. A typical run (360-480 B) fits one.

The limits:
- One link code holds 659 B.
- A two-part link holds 1200 B (lent by the page arena; "Two-part link" below).
- The card's section holds 1200 B (`kMaxSpecStore`, written straight into the store's staging buffer; a dense run with the probes is ~870-1100 B).
- A run past either limit is written without its probe lists, then without its matrix. Past that it keeps the older form there (link: version 3 below; card: version 6).

So the Share view tries, in order:
1. The record with its matrix in one code.
2. The same record in two parts.
3. The record without the matrix, in one code or two parts.
4. Version 3.

An LZ4 block that saves a quarter goes first in each (`ShareRecord::begin`), so a record that packs under 659 B stays one code.

The common-limit table (`kCommonLimits`, `tools/pdspec_limits.tsv`) is append-only per check, and each check's matrix columns (`cols`
in `kDefs`) are frozen once released: stored and shared records hold the index and the row widths.

**Versions 1-3**

Built by `qrshare::records::pdspec()`, now only for a run too dense for version 7.

| Field | Layout |
|---|---|
| head (11 B) | `ver` u8 (3; 2 = the same record with `fails` as a u8 that saturates at 255, so a check with 624 fails reads 255; 1 = a run of the 41-cell tool), `end`, `why`, `families`, `cable`, `cable_ma50`, `cable_mv1000`, `rev`, `notes` as version 7, `n_cells` u8 (41, 48 or 51) |
| cell, per `n_cells`, in the tool's grid order | as version 7 without the common-limit bits; a pending cell is one `code` byte. `fails`: ver 3 LEB128, ver 1 and 2 a u8 |

A cell the record has no entry for reads pending. The penalty is not carried: a reader computes it from `fails` and `n` (`PD_SPEC_CHECK.md` "Score"). The run also has
a link form (kind `s` / `S`, below): the Share view opens it as one code, a phone opens the results page, and OK in the Share view
switches to this data frame (what `tools/k2_qr.py` imports). `tools/k2_qr.py decode` prints the verdicts, the worst values, the
per-family summary and the cable and revision (`tools/pdspec_blob.py decode_tool_record`, which also returns the version 7 matrix; the web twin is
`decodePdSpecRecord` in `tools/web/k2proto.js`, held against the same golden bytes: `tests/fixtures/qrshare.tsv` rows `pdspec`,
`pdspec_v1`, `pdspec_v3`, `pdspec_v7`, and `tests/fixtures/pdspec/tool_v7_gold.hex` with the cells the C++ reader got back, `tool_v7_gold.tsv`;
`tool_v7_unknown.hex`: a record with a check id the readers do not know).

## Measured capacity per part

Text length of one part is `len("K2:<tag><schema>:") + 3 * ceil(frame / 2)` with the base45 rule above; the smallest QR version
(level L) that holds it is read from the capacity table. Measured on the golden vectors of `tests/fixtures/qrshare.tsv`:

| Vector | Record | Parts | Text per part | QR version |
|---|---|---|---|---|
| identity | 26 B | 1 | 70 | 3 |
| pdcaps SPR (5 PDOs) | 26 B | 1 | 71 | 3 |
| pdcaps EPR (10 PDOs) | 46 B | 1 | 101 | 4 |
| emk plain | 91 B | 1 | 169 | 6 |
| boot | 173 B | 1 | 291 | 9 |
| card (format 8) | 204 B | 1 | 338 | 10 |
| emk with 8 quirk rows | 510 B | 2 (255 B each) | 415 | 11 |
| loop probe result | 399 B | 2 (200 + 199 B) | 333 | 9 |
| emk with 8 quirk rows, LZ4 flag | 239 B packed | 1 | 391 | 10 |
| card, LZ4 flag | 109 B packed | 1 | 197 | 7 |

The worst case is 330 payload bytes per part: a 346 byte frame, 519 base45 characters, 527 with the prefix, version 12 (65
modules, 73 with the 4 module quiet zone). The share view draws the code over the whole panel (look policy under "Link code
geometry"): a version 12 frame is a 219 px box at 3 px per module, centred.

## On the K2

- **Share view** (`Menu::Share`, remote page 18, `src/ui/ui_share.cpp`): one QR code, full screen and centred on the whole panel.
  - The page hides the button strip (`PageIf::hides_strip`). The code is the smallest version that holds the text, at the module size the look policy gives that version.
  - The caption (the title and `part i/n` for a K2 data frame, `Scan: ...` for a link) sits in the margin under the code when that holds a 14 px line (versions up to 11 and 14 to 20; not at 12, 13 or 21).
  - Otherwise the caption is left out and **long OK** shows a text view instead: what the code is, its QR version and module size, the wide-camera hint for a code that needs it, the keys. Long OK or BACK returns to the code, and any other key acts on it.
  - The parts of a multi part record cycle every 1.5 s. [+] / [-] page and stop the cycling, OK holds or resumes it, BACK returns. The screen repaints only when the part changes.
- **Memory:**
  - The record lives in a static 659 byte buffer (`ShareRecord::kBuffer`).
  - A record past one code (a dense PD Spec run, up to 1200 B, `ShareRecord::kLend`) is built in the last 1200 B of the page arena instead (`Ui::share_lend()`). Those bytes are idle while the Share view is the top page: the PD Spec chain under it uses at most about 3 KB of the 7 KB arena (a static_assert in `ui.hpp` keeps it so).
  - A page pushed over the Share view that would reach into them is refused (the arena's limit stops short of the lent bytes).
  - The bytes, and the record with them, go back when the Share view is destroyed or its open fails, so a two-part record is not kept for a later view.
  - The two-part link needs no .bss. The scratch arena could not lend the bytes: a lease ends with its call, and every paint of the view leases it.
  - Each paint encodes its part in the shared scratch arena and gives it back. No heap and no page member serve the encoder.
  - Per paint the arena holds either a link (code and temp, 2 x 1280 B; the link text built at the front of temp and the pixel line over temp after the encode) or a K2 data frame (its text, code and temp, about 1.6 KB). It is a union of the two, 2560 B of the 2816 B arena, so bss is unchanged.
- A link of more than 644 characters (version 18 and up) first wipes the panel and says `Preparing code...` in the middle. It then encodes with the generator's poll hook set to `lcd::pump` (USB and the idle hook are served once per mask candidate, eight times), wipes and draws the code.
- **Long OK = Share** (`docs/ui/UI_DESIGN.md`) on: a saved cable (Who's attached, Actions, Saved cables), the Who's attached Source tab, a report
  card (Tools, Report cards, detail), the charger test Results page (the card of that run), the Diag page (the log) and the
  Loop probe page (Tools, Loop probe: the last result; a finished run opens the share view by itself).
  A record that LZ4 shrinks by 25 % or more goes out packed (the flag above); the share view packs in place in the scratch arena.
- Left out: built-in chips and the identity record have no opener (the LOG head carries the git string and uptime; no text
  headroom left for a second chooser; the identity and boot-info links and page views exist and are tested, so an opener is
  all that is missing); Black Box rings and captures are several KB, far over the 1320 B record limit (use `tools/pd_trace.py`).
- **Two-part links.** A record past one link code (659 B) and up to 1200 B opens as a two-part link (below, "Two-part link"):
  two codes, captioned `Scan 1 of 2: PD Spec results` and `Scan 2 of 2: PD Spec results`; [+] / [-] page them, they never
  cycle (the phone leaves the camera to open each), OK still switches to the K2 data frames (paged with [+] / [-] too). The
  text view (long OK) names the part and adds `+ or -: the other part`. The log (several KB) has no link form; the 8-row quirk
  cable fits one code as a version '2' link (189 B schema 2 record, 302 characters, QR version 11).
- **A record that fits one link opens as a link, not as the K2 data frame.** The kinds with a link form are the report card,
  a cable (e-marker record), the source's PDOs, the firmware identity, the boot info and a PD Spec run (table under "Link form"). Long OK on the
  charger test Results page, the Cards detail, a saved cable, a live e-marker read or the Who's attached Source tab opens the Share view
  showing one code that holds a web address; a phone camera opens the results page (`docs/site/r/`) and the page shows the
  record. OK in the Share view switches to the K2 data frame (what `tools/k2_qr.py` imports) and back; the strip names the code
  the press switches to (`Link` / `K2 data`). The caption under the link follows the kind: `Scan: full results` (card),
  `Scan: cable details`, `Scan: charger offers`, `Scan: firmware info` (identity and boot info), `Scan: PD Spec results`. A record that does not fit
  one link (the log) has no link form and no toggle: it opens as the K2 data frames, as before. The card and the cable go out
  as version '2' links (their schema 2 record, packed in place in the share record buffer); the other kinds stay version '1'.
- **Boot info**: a key-mode boot whose key (PLUS or OK) is held 3 s from the plug-in shows the BI record as a QR code on the boot
  screen (`docs/img/ui/bootscreen.png`); a key released sooner goes straight to the normal UI, and a comeback boot (no key)
  never shows it. The remote `bootinfo` command has the record either way. It stays
  the K2 data frame: the boot info as a link is 290 characters, QR version 11, which is 61 modules, and at the screen's 3 px
  per module that is 207 px beside the 40 px text block, over the 240 px panel. The results page reads that data frame: scan it
  with a text scanner and paste the `K2:BI1:...` text into the page (or after its `#`), and it opens the boot report. The link
  form of the boot info is for the Share view. The boot screen's block of code and text is centred like the share code
  (a few pixels off the old position).
- Log lines: `[SHARE] type=<n> <bytes>B in <parts> part(s)` when a share opens, `[SHARE] nothing to share (<bytes> bytes)` when
  the record is empty or too large.

## On the host

`tools/k2_qr.py` is a second implementation of the frame format in Python, cross-checked against the firmware by the golden
vectors (`tests/fixtures/qrshare.tsv`, read by `tests/test_k2_qr.py` and `tests/test_qrshare_records.cpp`).

    python3 tools/k2_qr.py decode 'K2:EMK1:...' 'K2:EMK1:...'     # parts in any order, Markdown out
    python3 tools/k2_qr.py decode --json 'K2:EMK1:...' ...        # the raw structure as JSON (scripts, tests)
    python3 tools/k2_qr.py decode @parts.txt                      # one part per line
    python3 tools/k2_qr.py decode-link 'https://.../r/#1s....'    # a results link, Markdown (or --json)
    python3 tools/k2_qr.py decode-image part1.png part2.png       # scans with pyzbar, else the zbarimg program
    python3 tools/k2_qr.py encode --type emk --hex <record hex>   # one K2:... text per line

The default output is Markdown (`tools/qr_markdown.py`): one header line (kind, end state, tally, revision, cable, firmware where
the record has them), then tables for list-shaped data. A PD Spec run is a per-family summary table, a "Caps family" table (fail, note, worst finding per PD revision), then one table of the measured
checks (Family, Check, Verdict, Worst, Limit, n, Fails, Penalty, Note); only FAIL is upper case, units as the K2 writes them
(`20.01V`, `22.5ms`). A card reuses the group lines of `charger_summary.summarize_card`, a log its `t=+ms` lines. `--json` prints the
structure the decoders return, unchanged (a PD Spec run adds `caps_families`: the PDO order and R2.0..R3.3, each with fail and note counts, derived from the cells and the heard revision, no record field); golden output: `tests/fixtures/qr_markdown_*.md` (`K2_QRMD_WRITE=1` rewrites them).

Exit codes: 0 ok, 1 incomplete set (the output names the missing parts, `--json` has `missing`), 2 bad input, 3 `decode-image` with no QR reader installed.
A phone scanner shows the same `K2:...` text; paste it into `decode`.

`python3 tools/k2_remote.py bootinfo [--json]` reads the boot info over USB (remote command 0x35); it carries the same text as
the BI record.

## Two-part link

A record past one link code goes out as two links, each a whole address a phone camera opens:

    https://yarost12.github.io/open-k2-firmware/r/#<version><kind><i><n>.<base64url of: id u32 LE | slice>

- `<version>` and `<kind>` as in the one-code form (below); `<i>` is the part, 1 or 2, and `<n>` the count, 2. The digits after the
  kind break the one-code form's `<version><kind>.` on purpose: a page or tool that does not know parts refuses a part instead of
  reading half a record.
- `id` is the CRC-32 (zlib) of the whole record as carried (the LZ4 block for an upper case letter). It names the run, so parts of
  two runs never join, and it checks the join. Slices are equal, as in the K2 data frame: `S = ceil(len / n)`, part `i` carries
  bytes `[(i-1)*S, min(i*S, len))`.
- **Size.** Each part stays QR version 20 or less, where the 14 px caption still fits under the box (version 20: 210 px box,
  15 px margin; version 21: 218 px, 11 px, `qrview::caption_fits`). Version 20 holds 858 characters; the head is 52 (the base, 2
  characters of version and kind, 2 part digits, the dot), which leaves 806 characters of base64url: 604 bytes, the 4 byte id and
  600 bytes of slice. Two parts carry at most **1200 B** (`qrshare::link::kMaxPartsRecord`), the page arena's lent bytes. Allowing version 21
  parts would carry 1306 B but leave the parts unlabelled.
- **Which records.** Every kind with a link form takes the rule (`link::link_parts()`: 1 when the record fits one code, 2 up to
  1200 B, else none). In practice only a PD Spec run is that large: the card (v2, at most 659 B with its Deep block), the cable (v2,
  at most 189 B), the PDOs, the identity and the boot info all fit one code; the log has no link form. The Deep card still drops its
  Xiaomi block past one code (converting it is not free: the card's v2 packer caps at one code).
- **K2.** `link::encode_part()`; the share view's `codes()` is the count of the form on show (link parts or K2 data frames), and
  `index()` picks one (`src/ui/ui_share.cpp`).
- **The page** (`docs/site/r/view.js`). A phone camera opens each code in a new tab, so the parts meet in `localStorage` (one per
  site, shared by its tabs; `sessionStorage` is per tab), under `k2-parts:<version><kind><n>-<id hex>`, kept 30 minutes (expired
  sets are dropped on every visit). A lone part shows "Part 1 of 2" with the text "This PD Spec run takes 2 codes. Part 1 is in.
  Press + on the K2 to show part 2, then scan it." and nothing goes into the history. When the other part comes in (either
  order, either tab), the tab that has the set joins it, checks the CRC-32, and draws the record; the first tab hears the
  `storage` event and draws it too. The joined record becomes an ordinary one-code text (`1s.<base64url>` or `1S.`) of any
  length: the address, the history, Copy text, Share link and Compare take it unchanged. A set that does not add up is refused
  and dropped; parts of two runs wait apart. With no storage (a private window that refuses it) the page says so: paste both
  links into the Paste box, one per line. Readers: `docs/site/r/card.js` `splitPart` / `joinParts`, `tools/web/k2report.js`
  `shareText`, `tools/k2_qr.py` `split_part` / `join_parts` / `decode_links` (`decode-link P1 P2`, any order; exit 1 names a
  missing part).
- **Tests.**
  - `tests/test_qrshare_link.cpp` covers the rule, the encoder, every part a version 20 code the independent reader returns, and the goldens `tests/fixtures/qrlink_parts.tsv` (frozen bytes).
    - Frozen: the all-wide worst version 7 record, 979 B, LZ4 724 B.
    - Frozen: a dense run with 20 check ids from 200 up (past any table for a while), 820 B.
    - A longer check table moves neither, and the builders leave out their highest ids to stay two parts.
  - `tests/test_ui_share.cpp`: the share view in four rotations.
  - `tests/test_qrlink.py`.
  - `tests/test_linkparts.mjs`: the page's readers against `tests/fixtures/qrlink_parts_decoded.json`, and headless Chrome with the two parts in two tabs, both orders.

Measured (byte mode, level L; box = (modules + 8) x 2 px):

| Record | As carried | Part links (characters) | QR version | Box | Caption |
|---|---|---|---|---|---|
| all-wide worst run, 979 B | 724 B LZ4 | 540 + 540 | 16 + 16 | 178 px | fits |
| dense run + 20 new ids, 820 B | 820 B | 604 + 604 | 17 + 17 | 186 px | fits |
| the cap, 1200 B (incompressible) | 1200 B | 858 + 858 | 20 + 20 | 210 px | fits (15 px margin) |

## Link form (one code, one record)

    https://yarost12.github.io/open-k2-firmware/r/#<version><kind>.<base64url>

- The base is one constant (`qrshare::link::kBase`, `include/k2/ui/qrshare_link.hpp`). Everything after `#` is the data: a
  browser never sends the fragment to the server, so the page decodes it on the phone and nothing is logged anywhere.
- `<version>` is the link version digit. `1` means schema 1 of every record below. `2` means the bit-packed schema 2 record
  (section "Schema 2" above) of the card and the cable, uncompressed, with the same kind letters as version '1'. Version '1'
  links stay valid; a page that does not know a version digit, or a version '2' form of a kind that has none, says so instead
  of guessing. `<kind>` is one letter: lower case is the record as the K2 builds it for the K2 data frame
  (`include/k2/ui/qrshare_records.hpp`), upper case is its LZ4 block, used when LZ4 saves at
  least 25 %, the same rule and the same block as the frame's packed flag (on a version '2' link the record is already the v2
  form, never packed). The card's packed letter is `z` (kept from the first
  version of the link, so links already in circulation read the same). `<base64url>` is RFC 4648 section 5 without padding.

  | Letter (as built / packed) | Record | Frame type |
  |---|---|---|
  | `c` / `z` | charger report card: as the store keeps it (`0xA6`, type, length, 0, payload (card format 3 to 11), CRC-16/CCITT-FALSE (little endian); the page checks the CRC and the length) on version '1'; its schema 2 record on version '2' | CARD |
  | `e` / `E` | cable: the EMK record (name, e-marker record, quirk block when present) on version '1'; its schema 2 record on version '2' | EMK |
  | `p` / `P` | the source's PDOs | PDC |
  | `i` / `I` | firmware identity | ID |
  | `b` / `B` | boot info | BI |
  | `s` / `S` | PD Spec run (the type 9 record as built, ver 1 to 3; link version '1' only) | PDS |
  | `t` | a plain ASCII text record, NUL padded, read up to the first NUL; version '1' only, never packed — the code of the QR scan test (below) | – |

- Which records get a link form is one rule (`qrshare::link::fits()`). The record that goes into the link (packed or not, or already a v2 record) must make a link of at most 929 characters, the byte-mode capacity of QR version 21 at level L (101 modules, 2 px each on the panel, read by the main camera in the owner's scans).
  - The base (with the `#`) is 47 characters and `<version><kind>.` 3, which leaves 879 characters of base64url: at most 659 record bytes.
  - A larger record (a dense PD Spec run, up to the 1200 bytes the page arena lends) goes out as a two-part link (above).
  - The largest one-code link of the other kinds is the 510 byte cable record as held, 730 characters, QR version 19.
  - Before the look policy the limit was one version 11 code, 321 characters and 203 bytes. A cable with many quirk rows, a 510 byte record, had no link until now.
  - What fits:
    - The card as a version '2' link: 68 to 109 B for the golden and captured cards (141 to 196 characters), and 187 B (300 characters) in the synthetic all-limits worst case. The v2 card always fits with room.
    - The card as a version '1' link: the format-8 card is 204 B and makes a 322 character link, one character to spare. Formats 3 to 6 were at most 196 B (312 characters) and still decode.
    - The identity (at most 64 B), the PDOs (at most 50 B), the boot info (about 180 B, 290 characters).
    - A cable with up to 8 quirk rows: 189 B as a version '2' record (a 302 character link). As a version '1' link, a cable with up to 4 quirk rows is 261 characters packed.
    - A PD Spec run: the golden 48-cell run is 344 B (a 509 character link). A run up to 659 B is one code of at most 929 characters, QR version 21. A run past it, up to 1200 B, is a two-part link.
  - The log has no link form.
  - The text is built at paint time in the share view's scratch text buffer, so no new resident buffer exists.
- The page (`docs/site/r/`) reads the fragment and shows, for every kind, a header, a row of tiles and a full view in sections:
  - PD Spec run (`s` / `S`): one tile per family (Caps order and Caps R2.0 to R3.3, then Fixed, PPS, AVS, Timeout, Reset, EPR AVS) with its counts and worst finding. Then:
    - "The run": how it ended, families, the cable presented, the source revision heard, the score, the record version.
    - A "Caps by PD revision" section.
    - One section per family with every check: verdict, worst, limit, where seen, count, fails, penalty, a caps note.
    - The page reads the check table from the site's `k2proto.js` (`docs/site/r/pdspec.js` on `decodePdSpecRecord`, `pdSpecLimit`, `pdSpecAt`), loaded only for this kind. `tests/test_recordspage.mjs` holds it against the Python decoder's golden (`tests/fixtures/qrlink_decoded.json`).
  - Card (version '1' or '2', both give the same view): titled with the K2's card name (the typed name, else the vendor or VID:PID and the power, then the number: `ANKER 100W N3`).
    - One badge per capability (what the charger achieved, with a glyph and a word besides the colour) sits above the full results.
    - The ResultGrid adds the K2's OEM line (Lenovo, HP, Xiaomi). The notes use the K2's words.
    - Each step carries its judged window, the reading, a UFCS mode and a Xiaomi mode's before and after.
    - A Deep card (format 11) adds the "Deep run details" section (see "Card format 11");
  - cable (version '1' or '2'): name, type, maker, current, voltage, USB speed, EPR, whether the record check value matches, the five identity words, and
    the quirk policy and rows when the cable has them;
  - source: the offers table (PDP, revision, header, fingerprint, every PDO with its flags and raw word, the R3.2 / R3.3 caps rules);
  - identity and boot info: firmware version, build (a `-dirty` build is amber), remote protocol; boot mode, keys held, reset
    cause, VBUS and CC voltages, the Rd move, the first seconds' writes;
  - text (`t`): one tile, "QR scan test" with the text the code carried.

  A missing or damaged fragment gives a plain message and a paste box. **The page reads the K2 data frame too**
  (`K2:<tag><schema>:<base45>`, what a phone scanner shows for the boot screen's code or the Share view's "K2 data" code): paste
  it into the box, or put it after the `#` (`.../r/#K2:BI1:...`; a browser's `%20` for a base45 space is read back). The
  reader in `docs/site/r/card.js` (`splitFrames()`, called by `splitLink()`) is the JS twin of `tools/k2_qr.py`: base45, the
  frame and record CRC-32, the tag to kind map (BI, EMK, PDC, CARD, ID), packed (LZ4) frames, and schema 2 card and cable frames
  expanded to the schema 1 record; the record then goes through the same decoders and views as a link of the same kind.
  A record of several parts takes one `K2:` line per part, in any order (blank lines and CRLF are fine); with a part missing
  the page says how many parts the record has and which are missing. A part is checked on its own and the parts are checked
  against each other (same record, no duplicate part), so a mixed or damaged set is refused. The log (LOG) is not a record
  the page shows: it says to use `tools/k2_qr.py`. A frame of a schema the page does not read says so. A link of a letter
  the page does not know, or of a version it does not read, says so. It makes no network request.
  Tests: `tests/test_dataframes.mjs` (the boot screen's real frame, every single-part golden of `tests/fixtures/qrshare.tsv`,
  two-part cables, damaged and mixed sets).
- **One renderer, one history, sharing.** The page draws with the dashboard's renderer (`tools/web/k2report.js`, tier "qr": only
  what the code carries; the dashboard draws the same reports in full). A v2 card link that carries the steps block draws the card's
  ResultGrid (the K2's lines, `tools/web/ctgrid.js`) and Notes above the steps table; a shared file that failed to load is said in a
  red line ("tables did not load"), never a blank page. Every reading is saved in the browser (IndexedDB, `tools/web/k2history.js`)
  under its charger fingerprint; the dashboard on the same site sees the same history (Saved results). A PD Spec record and a cable carry
  no fingerprint and go under "Unfiled". The history lists readings by charger: open, rename, delete, clear all, and compare two runs of
  one charger (a value counts as changed when it moves more than 5 % of its pass window; a one-sided limit uses the limit, a word check its
  words). **Copy text** puts the code's text on the clipboard, **Share link** hands the address to the phone's share sheet (else copies it);
  the Paste box here and on the dashboard takes that text or the whole link. A card the dashboard read from the K2 is saved as the
  version '1' link text of its payload, so it shares like a scanned one; a PD Spec run read from the K2 is saved as `K2B.s.<base64url blob>`
  (the whole PSC blob, more than its QR record), which only the two pages read.
- A card holds no date. The page shows the card number, run number, boot count and K2 uptime instead. A charger tested again with
  the same result (`docs/features/CHARGER_TEST_FLOW.md`, "Repeated runs") keeps one card; the Run section then adds a "Same result" row
  (`N runs, last at boot B, up <time>`) and the header says `same result xN`. The repeat count is the most the format keeps (255).
- **QR scan test.** The `qrtest` remote command (`tools/k2_remote.py qrtest list` prints the fit table — version, px, quiet
  zone, box size, byte-mode characters, record bytes; `qrtest <version> <px> [quiet]` shows a full-screen code of that
  geometry, `qrtest stop` ends it) fills the panel with a valid max-length kind-'t' link: the record is the ASCII text
  `QR scan test v<NN> <N>px` NUL-padded to the version's record cap, so the link is exactly the longest one that version
  holds and the page (which reads the text up to the first NUL) labels it. Scan each row of the table with a phone and note
  which read and from how far; the owner's scan matrix is in `docs/dev/HW_TEST_PROCEDURES.md`.
- Decoders: `docs/site/r/card.js` (the link, LZ4, the version '2' expansion, the card) and `docs/site/r/records.js` (the other
  kinds, the 't' text) are the JavaScript
  twins of `tools/k2_qr.py`, key for key. Golden vectors: `tests/fixtures/qrlink.tsv` (written by `tests/test_qrshare_link.cpp`
  from the firmware's own encoder; a card row also holds the card as the firmware's JSON renderer writes it), read by
  `tests/test_qrlink.py` (Python, via `tools/k2_qr.py`) and `tests/test_cardpage.mjs` (the card, and format 11's block against `tests/fixtures/deep_decoded.json`, what `tools/k2_qr.py` reads from the golden Deep card; `K2_QRLINK_WRITE=1` rewrites it), and
  `tests/fixtures/qrlink_decoded.json`, what the Python decoders give for every other kind (`K2_QRLINK_WRITE=1` rewrites it),
  which `tests/test_recordspage.mjs` requires the page's decoders to give too.

### Link code geometry

One link code is byte mode at level L: the smallest version that holds the link, drawn **full screen and centred** on the
240 by 240 px panel (the page hides the button strip). The box is `(modules + 2 * quiet) * px`, modules = 4 * version + 17,
and the box and its caption line (14 px) are centred as one block (the box alone when the caption is not shown). Byte-mode
capacity at level L and the largest record whose link fits it, measured on the vendored generator:

| QR version | modules | byte-L chars | max record B |
|---|---|---|---|
| 11 | 61 | 321 | 203 |
| 12 | 65 | 367 | 237 |
| 13 | 69 | 425 | 281 |
| 14 | 73 | 458 | 306 |
| 15 | 77 | 520 | 352 |
| 17 | 85 | 644 | 445 |
| 18 | 89 | 718 | 501 |
| 20 | 97 | 858 | 606 |
| 21 | 101 | 929 | 659 |
| 24 | 113 | 1171 | 840 |

#### Look policy

One table (`qrview::look_for`) gives the module size and quiet zone of each version; the share view and the QR test page both
use it. It follows what the owner's phone cameras read:

| QR version | px per module | quiet | box (px) | camera |
|---|---|---|---|---|
| 1 to 13 | 3 | 4 | up to 231 (v13) | main |
| 14 to 21 | 2 | 4 | 162 (v14) to 218 (v21) | main |
| 22 and 23 | 2 | 4 | 226, 234 | wide camera only; hint `Use the wide camera` |
| 24 | 2 | 2 | 234 | wide camera only; hint `Use the wide camera` |
| 25 and up | none | | | not drawn |

The hint is for the text view (long OK) and the margin under the code when it holds a line; v22 to v24 are reached only by a
record over 929 characters, which the link rule does not produce today (the cap is version 21), so that row is the policy
for a later, bigger cap. Owner scans (qrtest rig, 2026-11-09): v13 at 3 px / quiet 4 (231 px, 425 characters) read with the
main camera; v18 at 2 px / quiet 4 (194 px, about 670 characters) read comfortably with the main camera; v21 at 2 px (about
930 characters) read; v24 at 2 px / quiet 2 (234 px, 1171 characters) read with the ultrawide camera only. (The v21 scan was
logged at a 210 px box; at quiet 4 the box is 218 px.) A 2 px, quiet 2 version 25 would be 238 px at quiet 1: out of the
policy. The look table is checked on the host for every version it can pick: the box is centred within 1 px (`test_qrview`,
`test_ui_share`), and decodes for the sizes the vendored decoder reaches (up to version 24).

The 14 px caption fits under the code only when the box leaves it room (versions up to 11 and 14 to 20); at 12, 13 and 21 the
margin is too small and the caption is left out: long OK shows the text view instead. Encoding a link of more than 644
characters (version 18 and up) takes a noticeable moment on the device, so the page says `Preparing code...` first and keeps
USB served through the encode (the poll hook runs once per mask candidate; the time per encode on the K2 is not measured yet).

## Capacity

Measured by `tests/test_qrshare.cpp` (`K2_DUMP=dir` prints the table), level L, alphanumeric mode:

| Version | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Alphanumeric characters | 25 | 47 | 77 | 114 | 154 | 195 | 224 | 279 | 335 | 395 | 468 | 535 |

Base45 turns 2 bytes into 3 characters, and an alphanumeric QR character costs 5.5 bits, so base45 text is about 3 % larger
than the same bytes in byte mode. The text form is chosen for the readable prefix and the plain copyable text, not for
density.
