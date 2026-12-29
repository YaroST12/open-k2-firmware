#!/usr/bin/env python3
"""Writes the golden vectors of a saved cable with a full read, from the documented layout (not from the firmware's code):
cable_full_record.hex is the stored record (K2E2: K2E1's 98 bytes, then the quirk block with the Discover SVIDs and Modes
answers). Run from the repository root: python3 tests/fixtures/gen_cable_full.py"""
import pathlib
import struct

NAME = "APPLE 240W"
VDOS = [0xFF00A041, 0x180005AC, 0x00001234, 0x12340101, 0x00024643]
SVDM_MASK = 0xFFFF80DF
ACK, SOP_P = 0, 1


def row(svid, cmd, words):
    rep = list(words) + [0] * (6 - len(words))
    return struct.pack("<4B12I", SOP_P, ACK, 0, len(words), svid << 16 | 0x8000 | cmd, SVDM_MASK, 0, 0, 0, 0, *rep)


def record():
    body = NAME.encode().ljust(20, b"\0") + bytes([2]) + struct.pack("<5I", *VDOS)
    body = body.ljust(65, b"\0")
    emrec = body + bytes([(sum(body) + 0xA5) & 0xFF])
    rows = [row(0xFF00, 2, [0x8087FF01, 0]), row(0x8087, 3, [0x000B0001]), row(0xFF01, 3, [0x00000C0C])]
    block = bytes([0, 0, len(rows)]) + b"".join(rows)
    return b"K2E2" + struct.pack("<HH", 1, 1) + NAME.encode().ljust(24, b"\0") + emrec + block


def main():
    here = pathlib.Path(__file__).parent
    h = record().hex()
    (here / "cable_full_record.hex").write_text("".join(h[i:i + 64] + "\n" for i in range(0, len(h), 64)))


if __name__ == "__main__":
    main()
