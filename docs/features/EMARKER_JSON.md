# Saved-cable JSON (`k2-emarker`, format version 1)

Every cable saved in the e-marker library (`include/k2/pd/emlib.hpp`) exports as this JSON:
`k2_remote.py emarker export <id>` reads the stored record from the K2 and writes it. The flash format stays binary.
`k2::emjson::render()` (`src/pd/emjson.cpp`) writes the same document without `quirks` and `full_read`; no command
uses it. Golden vectors: `tests/fixtures/cable_record.json` and `cable_full.json` (`gen_cable_full.py`).

Updated 2026-12-29: full read (`quirks`, `full_read`), exported by `k2_remote.py`
Updated 2026-12-13: prose pass

```json
{
  "format": "k2-emarker",
  "version": 1,
  "id": 3,
  "revision": 2,
  "name": "Desk USB4",
  "auto_name": "Apple 240W",
  "record": "<132 hex digits>",
  "cable": {
    "vid": "0x05AC",
    "vendor": "Apple",
    "pid": "0x1234",
    "xid": "0x00001234",
    "type": "passive",
    "speed": "USB4 Gen3 (40G)",
    "current_a": 5,
    "max_v": 50,
    "max_w": 240,
    "latency": "10-20 ns (~2 m)",
    "vconn_required": false,
    "epr": true,
    "pd_rev": 2,
    "vdos": ["0xFF00A041", "0x180005AC", "0x00001234", "0x12340101", "0x00024643"]
  }
}
```

| Field | Meaning |
| :--- | :--- |
| `format`, `version` | document type and its format version. A reader must ignore fields it does not know; a change that breaks existing fields bumps `version`. |
| `id` | the cable's number in the library, 1..9999, stable through renames; the sequence the K2 has (it has no clock, so there is no timestamp) |
| `revision` | 1 for a new cable, +1 for every rename |
| `name` | the user's name: 1..24 characters from `[A-Za-z0-9 -_.]`; defaults to `auto_name` (with `-2`, `-3` on a collision). It is also the file name. |
| `auto_name` | `<brand> <watts>` computed from the record (`k2/pd/emname.hpp`). The brand comes from the VID, and the watts read `60W`/`100W`/`240W`. An unlisted VID gives `0xVVVV-<USB version>-<watts>` (`USB2`, `USB3.2G1`, `USB3.2G2`, `USB4G3`, `USB4G4`). A second cable with the same name gets `-2`, `-3` |
| `record` | The raw 66-byte record as upper-case hex: name[20], PD spec rev, five VDOs (VDM header, ID header, cert stat, product, cable VDO 1), reserved, checksum (`include/k2/pd/emrec.hpp`). This is the source of truth. Every field below is decoded from it. |
| `cable.vid`, `vendor` | ID header bits 15:0 and the vendor name from the firmware's table (`Unknown` when not listed) |
| `cable.pid`, `xid` | product VDO bits 31:16, cert stat VDO |
| `cable.type` | `passive` or `active` (ID header product type 3 or 4, as the e-marker page) |
| `cable.speed` | cable VDO 1 bits 2:0 |
| `cable.current_a`, `max_v`, `max_w` | Cable VDO 1 bits 6:5 and 10:9 (SVDM 2.x answers only). The deprecated 30 V and 40 V codes and every SVDM 1.0 answer read as 20 V. Watts are 60 (3 A), 100 (5 A, 20 V) or 240 (5 A, 50 V) |
| `cable.latency` | cable VDO 1 bits 16:13 |
| `cable.vconn_required`, `epr` | termination bits 12:11 nonzero; EPR Capable bit 17 (passive VDO v1.0, active VDO1 v1.3 with VBUS through) together with 5 A and 50 V |
| `cable.pd_rev` | the record's PD spec revision byte (1 = 2.0, 2 = 3.0) |
| `cable.vdos` | the five stored VDOs, `0x` + 8 hex digits |

## A cable saved after a full read

A save of the cable on the port keeps what its full read answered (Discover SVIDs, Discover Modes, on an active cable
SOP''), when that read was made of this cable: the answers become response rows of the record (K2E2,
`k2/pd/emk_full.hpp`), which a spoof of the entry replays on SOP'. SOP'' rows are stored and not answered yet. A cable
saved without them stays 98 B.

| Field | Meaning |
| :--- | :--- |
| `quirks` | the record's quirk block as upper-case hex: flags, default for other requests, row count, 52-byte rows (`k2/pd/emk_quirk.hpp`); absent for a plain record |
| `full_read.sop1` | `svids_ack` and `svids`: per SVID `svid`, `name` (`tbt3`, `dp` or null), `mode_answered`, `mode_vdo` (the first mode VDO) and its decode under `tbt` or `dp` |
| `full_read.sop2` | the same for SOP'', with `id_ack` and `id_vdos`; absent when SOP'' answered nothing |

A record holds eight rows, in this order: SOP' SVIDs, SOP' modes, SOP'' identity, SOP'' SVIDs, SOP'' modes. A cable that
answered more keeps the first eight; the save says how many were left out. A learned clone's own rows are in `quirks`
too, and its discovery answers show under `full_read`.

A plain entry of the same cable takes a fuller read at the next save and keeps its number and name (its `revision`
rises). A learned clone with answers of its own is left alone and the read becomes a second entry.

## The record over USB

`EmLib` op 8 `[8, seq u16, off u16]` answers `[err, total u16, bytes from off]`: `"K2E1"` or `"K2E2"`, number u16,
revision u16, name(24), the 66-byte record, then for K2E2 the quirk block. Older firmware refuses the op.

## File names

Drive file names: the user name with every character outside `[A-Za-z0-9-_]` removed, upper case, cut to 8 characters. When that collides with another cable, or the name was cut, the short name is `<first 6 or fewer>~N` (`DESKUSB4.JSN`, `DESKU~1.JSN`). The long name is `<name>.json`.
