#!/usr/bin/env python3
"""Writes the golden vectors of a saved cable, from the documented layouts (not from the code under test):
cable_full_record.hex  the stored record after a full read (K2E2: K2E1's 98 bytes, then the quirk block with the
                       Discover SVIDs and Modes answers)
cable_full.json        its k2-emarker document (docs/features/EMARKER_JSON.md)
cable_record.json      the document of a cable without a full read, as emjson::render() writes it
Run from the repository root: python3 tests/fixtures/gen_cable_full.py"""
import json
import pathlib
import struct

VDOS = [0xFF00A041, 0x180005AC, 0x00001234, 0x12340101, 0x00024643]
SVDM_MASK = 0xFFFF80DF
ACK, SOP_P = 0, 1


def row(svid, cmd, words):
    rep = list(words) + [0] * (6 - len(words))
    return struct.pack("<4B12I", SOP_P, ACK, 0, len(words), svid << 16 | 0x8000 | cmd, SVDM_MASK, 0, 0, 0, 0, *rep)


def emrec(name):
    body = name.encode().ljust(20, b"\0") + bytes([2]) + struct.pack("<5I", *VDOS)
    body = body.ljust(65, b"\0")
    return body + bytes([(sum(body) + 0xA5) & 0xFF])


def block():
    rows = [row(0xFF00, 2, [0x8087FF01, 0]), row(0x8087, 3, [0x000B0001]), row(0xFF01, 3, [0x00000C0C])]
    return bytes([0, 0, len(rows)]) + b"".join(rows)


def record():
    name = "APPLE 240W"
    return b"K2E2" + struct.pack("<HH", 1, 1) + name.encode().ljust(24, b"\0") + emrec(name) + block()


def document(seq, revision, name, rec):
    return {
        "format": "k2-emarker", "version": 1, "id": seq, "revision": revision, "name": name, "auto_name": "APPLE 240W",
        "record": rec.hex().upper(),
        "cable": {"vid": "0x05AC", "vendor": "APPLE", "pid": "0x1234", "xid": "0x00001234", "type": "passive",
                  "speed": "USB4 Gen3 (40G)", "current_a": 5, "max_v": 50, "max_w": 240, "latency": "10-20 ns (~2 m)",
                  "vconn_required": False, "epr": True, "pd_rev": 2, "vdos": [f"0x{v:08X}" for v in VDOS]},
    }


def full_document():
    doc = document(1, 1, "APPLE 240W", emrec("APPLE 240W"))
    doc["quirks"] = block().hex().upper()
    tbt = {"tbt_mode": True, "speed": "10/20G", "rounded": True, "optical": False, "retimer": False,
           "uni_training": False, "active": False}
    dp = {"rate": "UHBR20", "cable": "passive", "pins": "CD"}
    doc["full_read"] = {"sop1": {"svids_ack": True, "svids": [
        {"svid": 0x8087, "name": "tbt3", "mode_answered": True, "mode_vdo": 0x000B0001, "tbt": tbt},
        {"svid": 0xFF01, "name": "dp", "mode_answered": True, "mode_vdo": 0x00000C0C, "dp": dp}]}}
    return doc


def main():
    here = pathlib.Path(__file__).parent
    h = record().hex()
    (here / "cable_full_record.hex").write_text("".join(h[i:i + 64] + "\n" for i in range(0, len(h), 64)))
    (here / "cable_full.json").write_text(json.dumps(full_document(), indent=2) + "\n")
    plain = document(3, 2, "Desk USB4", emrec("Apple-USB4G3-240W"))
    text = json.dumps(plain, indent=2)
    head = text[:text.index('    "vdos": [')]
    vdos = ", ".join(f'"0x{v:08X}"' for v in VDOS)   # emjson keeps the VDOs on one line
    (here / "cable_record.json").write_text(f'{head}    "vdos": [{vdos}]\n  }}\n}}\n')


if __name__ == "__main__":
    main()
