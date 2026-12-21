# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The web decoders (tools/web/k2proto.js) against the shell's (tools/twin_proto.py, tools/battery_rec.py, k2_remote.py pd-limit):
twin records, PREDICT, the PD limit status and config, the battery status block and run record decode to the same fields."""
import json
import os
import shutil
import struct
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import battery_rec as br  # noqa: E402
import k2_remote as kr  # noqa: E402
import twin_proto as tp  # noqa: E402
from test_twin_proto import PIXEL, PIXEL_REQ, V5_AVS, V5_EPR, V5_FULL, predict_payload  # noqa: E402
from test_k2_remote_battery import fixture_record, make_record, status_block  # noqa: E402

NODE = shutil.which("node")
CANON_V3 = bytes.fromhex("4b3254030619000000000000020243616e6f6e000000000000000000000000000000000000002c9101002cb104002cb14443"
                         "2cb10400000010320401020304b427")
CANON_V4 = bytes.fromhex("4b3254040619000000000000220243616e6f6e000000000000000000000000000000000000002c9101002cb104002cb14443"
                         "2cb104000000103204010203045238")


def js(fn, hexes):
    """Each hex payload through K2Proto[fn]; an exception comes back as {"error": message}."""
    src = ("const P=require(%s);const out=[];for(const h of JSON.parse(process.argv[1])){const b=Uint8Array.from(Buffer.from(h,'hex'));"
           "try{out.push(P[%s](b))}catch(e){out.push({error:e.message})}}console.log(JSON.stringify(out))"
           % (json.dumps(os.path.join(HERE, "..", "tools", "web", "k2proto.js")), json.dumps(fn)))
    r = subprocess.run([NODE, "-e", src, json.dumps([h.hex() for h in hexes])], capture_output=True, text=True, check=True)
    return json.loads(r.stdout)


def declared_record():
    """A version 4 record with every block: request, declared (2 PT, 6 SVIDs, 2 modes), observed, revision, sink_ext."""
    pdos = [0x0001912C, 0x0002D12C, 0x0004B12C, 0xC8DC212C]
    body = bytearray(b"K2T" + bytes([4, 9, 1 | 2 | 4 | 8 | 16]) + struct.pack("<HHH", 0x05AC, 0x7319, 0x1A3) + bytes([0x12, len(pdos)]))
    body += b"Laptop with a long name!"[:24].ljust(24, b"\0")
    for p in pdos:
        body += struct.pack("<I", p)
    body += struct.pack("<II", 0x3004B12C, 0x0004B12C)
    body += bytes([2, 6, 2]) + struct.pack("<II", 0x11223344, 0x55667788)
    body += struct.pack("<6H", 0xFF00, 0xFF01, 0x8087, 0x05AC, 0x1234, 0x5FC9)
    body += struct.pack("<HI", 0xFF01, 0x00000C45) + struct.pack("<HI", 0x8087, 0x00000001)
    body += struct.pack("<HBBBBIII", 0x05AC, 3, 1, 5, 4, 40000, 0xAABBCCDD, 0x01020304)
    body += struct.pack("<I", 0x32100000)
    body += bytes([4, 1, 2, 3, 4])
    return bytes(body) + struct.pack("<H", tp.crc16(bytes(body)))


@unittest.skipUnless(NODE, "no node")
class Twin(unittest.TestCase):
    def test_records(self):
        recs = [PIXEL, PIXEL_REQ, CANON_V3, CANON_V4, declared_record(), V5_EPR, V5_FULL, V5_AVS]
        for raw, got in zip(recs, js("decodeTwinRecord", recs)):
            want = tp.decode_record(raw)
            for k in ("raw",):
                want.pop(k)
            self.assertEqual(got, want)

    def test_bad_records(self):
        bad = bytearray(PIXEL)
        bad[-1] ^= 1
        v9 = PIXEL[:3] + bytes([9]) + PIXEL[4:]
        got = js("decodeTwinRecord", [bytes(bad), v9, PIXEL + b"\0"])
        self.assertEqual([g["error"] for g in got], ["twin record crc", "twin record version 9", "twin record length"])

    def test_predict(self):
        cases = [predict_payload(), predict_payload(kind=6, limiter=3, flags=2 | 4, mw=36000, want=55000), bytes([8])]
        got = js("decodeTwinPredict", cases)
        for raw, g in zip(cases[:2], got):
            want = tp.decode_predict(raw)
            want.pop("summary"), want.pop("note"), want.pop("caution")   # the tool's own texts; the web composes its own
            self.assertEqual(g, want)
        self.assertIsNone(got[2], "err 8: no charger list")


@unittest.skipUnless(NODE, "no node")
class Limit(unittest.TestCase):
    def test_status_and_config(self):
        st = bytes([1, 5, 0, 3, 1, 2, 7, 4]) + struct.pack("<III", 27000, 26800, 0x1234ABCD) + b"".join(struct.pack("<I", 0x0001912C + i) for i in range(7))
        cfg = bytes([1 | 2 | 8]) + struct.pack("<6HI", 9000, 3000, 0, 2500, 15000, 2000, 27000)
        g = js("decodePdLimit", [st])[0]
        self.assertEqual(g, kr.decode_pd_limit(st))
        c = js("decodePdLimitConfig", [cfg])[0]
        self.assertEqual(c, kr.decode_pd_limit_config(cfg))


@unittest.skipUnless(NODE, "no node")
class Battery(unittest.TestCase):
    def test_status(self):
        blocks = [status_block(), status_block(state=2, mode=2, wiring=1, phases=2, result=4, flags=4 | 8 | 1, rid=17, run_s=90061,
                                               phase_s=3600, uwh=(4294967295, 1), uah=(123456, 654321), eff=873, runs=12, next_wiring=1)]
        for raw, g in zip(blocks, js("decodeBatteryStatus", blocks)):
            self.assertEqual(g, br.decode_status(raw))

    def test_records(self):
        recs = [fixture_record(), make_record(3, "charge", "charge", "auto", 3600, 50_000_000, 1_000, 10_000_000, 0),
                make_record(4, "discharge", "discharge", "lost", 99, 0, 7, 0, 9, ver=1)]
        for raw, g in zip(recs, js("decodeBatteryRecord", recs)):
            self.assertEqual(g, br.decode_record(raw))



@unittest.skipUnless(NODE, "no node")
class Provenance(unittest.TestCase):   # CARDS op 8: k2proto decodeProv against report_card.decode_prov
    def test_records(self):
        import report_card as rcp

        def rec(flags, vid=0, pid=0, vdo1=0, vdo2=0, a=0, v=0, speed=0, builtin=0, seq=0, it=3):
            return (bytes([1, flags, 1, 4, 2]) + it.to_bytes(3, "little") + (0x0BCD1234).to_bytes(4, "little") + vid.to_bytes(2, "little")
                    + pid.to_bytes(2, "little") + vdo1.to_bytes(4, "little") + vdo2.to_bytes(4, "little") + bytes([a, v, speed, builtin])
                    + seq.to_bytes(2, "little"))
        cases = [(rec(0x23, 0x2717, 0, 0x00082040, 0, 5, 20, 2, 3), b"Xiaomi 6A"),
                 (rec(0x3D, 0x2B01, 0x4051, 0x000A2640, 0x11, 5, 50, 4, it=99999), b""),
                 (rec(0x23, 0x2B01, 0x4051, 0x000A2640, 0, 5, 50, 4, 0, 7), b"My clone"),
                 (rec(0x02), b""), (rec(0x00), b""), (rec(0x40), b""), (rec(0x20, speed=6), b"")]
        got = js("decodeProv", [r + n for r, n in cases])
        for (r, n), g in zip(cases, got):
            self.assertEqual(g, rcp.decode_prov(r, n.decode()))
        self.assertIsNone(got[-1]); self.assertIsNone(got[-2])
        self.assertEqual(got[0]["cable_seen"]["name"], "Xiaomi 6A")
        self.assertEqual(got[1]["fw"], "1.4.2-99999-0bcd1234-dirty")
        self.assertIsNone(got[4]["fw"])


if __name__ == "__main__":
    unittest.main()
