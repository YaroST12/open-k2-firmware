# Charger test results

Raw outputs of K2 runs, one folder per charger: `k2_remote.py pd-spec result` (PD Spec), `tools/ct_start.py` (charger test) and the source caps. Each file names the firmware, the port and the cable or spoof in its first line when known. PD Spec rules change between builds: compare runs of the same build.

| Charger | Reports | Files |
|---|---|---|
| Baseus 140W | VID 2717, PDP 100 W over its Xiaomi protocol, PD rev 3.2 | [baseus-140w](baseus-140w/) (2026-11-28, pre-1.4.0 builds) |
| Xiaomi 55W 20K power bank | VID 2B01 (ZIMI), PD 3, 5/9/12/15 V 3 A, 20 V 2 A, PPS 5-11 V 3 A (5 A with the Xiaomi spoof), PPS 5-20 V 2 A | [xiaomi-55w-bank](xiaomi-55w-bank/) (2026-11-29) |
| UGREEN Nexode Air 65W | VID 2FE6 (ISMARTWARE), PD rev 3.2, PDP 65 W, 5/9/15 V 3 A, 20 V 3 A (3.25 A with a 5 A cable), PPS 5-11 V 3 A (4.5 A with a 5 A cable), PPS 5-21 V 3 A, AVS 9-20 V; sends AVS ~300 ms after the first list | [ugreen-65w](ugreen-65w/) (2026-11-28/29) |
