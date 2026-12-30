#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Which K2 a host tool drives, when more than one is on the PC.

Each K2 reports its own USB serial, 8 hex digits, shown by  python3 tools/k2_select.py list  and on its K2 page. The
tools follow its USB port path (the sysfs name, e.g. 3-2.1): the bootloader reports one serial on every K2 ("20230727"),
so only the port survives the app -> bootloader -> app re-enumeration of a flash. Firmware before the serial reports
"0001" on every K2. Select with --k2 <id> or K2_DEVICE=<id>; <id> is one of
    4ED13138         a serial, any case (the K2 must be running the app)
    3-2.1            a port path
    /dev/hidraw3     the hidraw node of that K2 (also hidraw3)
    usb:3:24         bus:address (changes at every re-enumeration)
    any              no selection and no sysfs scan at start (the tests): opening a K2 still refuses when several are plugged in
Every form is resolved once, at the start, to the port path, which is written to K2_DEVICE, so child processes and the
steps after a reset keep the same K2. With no selector and one K2 plugged in, apply() pins that K2; with two or more
it refuses and lists them: never picks one silently. The listing reads sysfs only (no USB traffic). K2_SYSFS
overrides /sys and K2_PROC /proc (tests).

    python3 tools/k2_select.py list [--json] [--ping]
    python3 tools/k2_select.py free [--k2 ID]       exit 0 when no tool holds that K2 (or, without ID, the old global lock)
                                                    and no other program, such as a browser, has it open
    python3 tools/k2_select.py resolve [--k2 ID]    prints the port path
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import k2_lock  # noqa: E402

VID, PID = 0x0716, 0x5060
ENV = "K2_DEVICE"
ANY = "any"
BOOT_PRODUCT, BOOT_SERIAL = "WITRN.K2", "20230727"   # bootloader USB strings
OLD_SERIAL = "0001"                                  # every K2's app before it had a serial of its own
APP_PRODUCT = "Open-K2"                               # prefix of the app's "Open-K2 Logger"
_PORT = re.compile(r"^\d+-\d+(\.\d+)*$")
_pinned = {}   # raw selector -> port path, for selectors that need a sysfs lookup


class K2SelectError(k2_lock.DeviceLockTimeout):
    """The selector names no K2, or several. A subclass of the lock timeout so every tool's existing lock handler
    catches it too; k2_remote tells it apart."""


class NoSuchK2(K2SelectError):
    pass


class AmbiguousK2(K2SelectError):
    pass


def sys_root():
    return os.environ.get("K2_SYSFS", "/sys")


def is_port(s):
    return bool(_PORT.match(s or ""))


def _read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return None


def mode_of(product, serial):
    if (product and BOOT_PRODUCT in product) or serial == BOOT_SERIAL:
        return "bootloader"
    if (product or "").startswith(APP_PRODUCT):
        return "app"
    return "unknown"


def _children(dev_dir):
    """(hidraw names, tty names) below one USB device directory; the walk stops inside those two directories."""
    hid, tty = [], []
    top = os.path.realpath(dev_dir)
    for cur, dirs, _files in os.walk(top):
        if cur[len(top):].count(os.sep) > 5:
            dirs[:] = []
            continue
        base = os.path.basename(cur)
        if base == "hidraw":
            hid += [d for d in dirs if d.startswith("hidraw")]
            dirs[:] = []
        elif base == "tty":
            tty += [d for d in dirs if d.startswith("tty")]
            dirs[:] = []
    return sorted(hid), sorted(tty)


def list_k2s(root=None):
    """Every K2 (app or bootloader) on the USB bus, by port path: dicts with port, bus, devnum, serial, product, mode,
    hidraw (["/dev/hidraw3"]), tty (["/dev/ttyACM0"]), usb (the "usb:<bus>:<addr>" vendor-pipe path)."""
    base = os.path.join(root or sys_root(), "bus", "usb", "devices")
    out = []
    try:
        names = sorted(os.listdir(base))
    except OSError:
        return out
    for name in names:
        if not is_port(name):
            continue
        d = os.path.join(base, name)
        if _read(d + "/idVendor") != f"{VID:04x}" or _read(d + "/idProduct") != f"{PID:04x}":
            continue
        hid, tty = _children(d)
        product, serial = _read(d + "/product"), _read(d + "/serial")
        bus, dev = _read(d + "/busnum"), _read(d + "/devnum")
        out.append({"port": name, "bus": int(bus) if bus else None, "devnum": int(dev) if dev else None,
                    "serial": serial, "product": product, "mode": mode_of(product, serial),
                    "hidraw": ["/dev/" + h for h in hid], "tty": ["/dev/" + t for t in tty],
                    "usb": f"usb:{bus}:{dev}" if bus and dev else None})
    return out


def holders(k):
    """The other programs that have this K2 open, which no lock shows (a browser over WebHID or WebUSB): ["chrome (pid 12)"].
    Only processes of this user can be read."""
    proc = os.environ.get("K2_PROC", "/proc")
    nodes = set(k["hidraw"]) | ({f"/dev/bus/usb/{k['bus']:03d}/{k['devnum']:03d}"} if k["bus"] and k["devnum"] else set())
    out = []
    for pid in sorted((p for p in os.listdir(proc) if p.isdigit()), key=int):
        if int(pid) == os.getpid():
            continue
        fds = os.path.join(proc, pid, "fd")
        try:
            links = [os.path.join(fds, fd) for fd in os.listdir(fds)]
        except OSError:
            continue
        for link in links:
            try:
                if os.readlink(link) in nodes:
                    out.append(f"{_read(os.path.join(proc, pid, 'comm')) or 'a program'} (pid {pid})")
                    break
            except OSError:
                continue       # closed meanwhile
    return out


def serial_of(k):
    """This K2's own serial, or None: the bootloader and older firmware report one fixed for every K2."""
    s = k["serial"]
    return s if k["mode"] == "app" and s and s != OLD_SERIAL else None


def k2_of_tty(path, k2s=None):
    """The K2 whose shell port `path` is (a /dev/serial/by-id link or /dev/ttyACMn), or None."""
    name = os.path.basename(os.path.realpath(path))
    for k in (list_k2s() if k2s is None else k2s):
        if any(os.path.basename(t) == name for t in k["tty"]):
            return k
    return None


def describe(k, fw=None, hw=None):
    parts = [k["port"], k["mode"]]
    if fw:
        parts.append(f"fw {fw}")
    if hw:
        parts.append(f"HW {hw}")
    parts += [" ".join(k["hidraw"]) or "no hidraw", " ".join(k["tty"]) or "no tty", f"serial {k['serial']}"]
    return "  ".join(parts)


def listing(k2s):
    return "\n".join("  " + describe(k) for k in k2s) or "  (no K2 on the USB bus)"


def find(selector, k2s=None):
    """The one K2 a selector names (see the module doc); NoSuchK2 / AmbiguousK2 with the listing otherwise."""
    k2s = list_k2s() if k2s is None else k2s
    s = selector.strip()
    if is_port(s):
        hits = [k for k in k2s if k["port"] == s]
    elif s.startswith("usb:"):
        hits = [k for k in k2s if k["usb"] == s]
    elif s.startswith("hidraw") or s.startswith("/dev/hidraw"):
        node = s if s.startswith("/") else "/dev/" + s
        hits = [k for k in k2s if node in k["hidraw"]]
    else:
        hits = [k for k in k2s if (k["serial"] or "").upper() == s.upper()]
    if not hits:
        boot = any(k["mode"] == "bootloader" for k in k2s)
        raise NoSuchK2(f"no K2 matches --k2 / {ENV} {s!r}; the K2s on this PC:\n{listing(k2s)}" +
                       ("\nA K2 in the bootloader does not report its serial: name it by its port path." if boot else ""))
    if len(hits) > 1:
        raise AmbiguousK2(f"{s!r} matches {len(hits)} K2s (the bootloader and older firmware report one serial on every "
                          f"K2; use a port path):\n{listing(hits)}")
    return hits[0]


def selector():
    """The raw selector from the environment, or None (unset, empty or "any")."""
    v = os.environ.get(ENV, "").strip()
    return None if v in ("", ANY) else v


def current():
    """The port path K2_DEVICE selects, or None for no selection. A port path needs no sysfs (the K2 may be in the
    middle of a re-enumeration); any other form is resolved once, and K2_DEVICE then holds the port path: a child
    started after a reset into the bootloader could not find the serial."""
    v = selector()
    if v is None or is_port(v):
        return v
    if v not in _pinned:
        _pinned[v] = find(v)["port"]
    os.environ[ENV] = _pinned[v]
    return _pinned[v]


lock_key = current


def apply(arg=None):
    """Resolve --k2 (or K2_DEVICE) to a port path and export it in K2_DEVICE for this process and its children. No
    selector: the only K2 on the bus is pinned, none leaves it unset, two or more raise AmbiguousK2. Returns the port."""
    raw = (arg or "").strip() or os.environ.get(ENV, "").strip()
    if raw == ANY:
        os.environ[ENV] = ANY
        return None
    if raw:
        port = raw if is_port(raw) else find(raw)["port"]
    else:
        k2s = list_k2s()
        if len(k2s) > 1:
            raise AmbiguousK2(f"{len(k2s)} K2s on this PC and none selected: pass --k2 <id> or set {ENV}=<id>:\n"
                              f"{listing(k2s)}")
        port = k2s[0]["port"] if k2s else None
    if port:
        os.environ[ENV] = port
    return port


def add_argument(parser):
    parser.add_argument("--k2", metavar="ID", default=None,
                        help=f"which K2 when several are plugged in: its serial or USB port path (python3 tools/k2_select.py "
                             f"list), else {ENV} (default: the only K2; with two or more it refuses and lists them)")


def apply_cli(args, prog=None):
    """apply(args.k2) for a CLI main: None when fine, else 2 after printing why (no traceback)."""
    try:
        apply(getattr(args, "k2", None))
    except K2SelectError as e:
        print(f"{prog or os.path.basename(sys.argv[0])}: {e}", file=sys.stderr)
        return 2
    return None


def child_args():
    """["--k2", port] for a child command line (so ps shows which K2 it drives), [] when nothing is selected."""
    p = current()
    return ["--k2", p] if p else []


# ---- scoping what the host stacks enumerate to the selected K2 ----

def scope_hid(devs):
    """The hidapi enumeration restricted to the selected K2 ([] when it is absent); unchanged without a selection."""
    port = current()
    if port is None:
        return list(devs)
    mine = {n for k in list_k2s() if k["port"] == port for n in k["hidraw"]}
    out = []
    for d in devs:
        p = d.get("path")
        s = os.fsdecode(p) if p else ""
        if s in mine or s.split(":")[0] == port:     # a libusb-backend hidapi path reads "3-2.1:1.0"
            out.append(d)
    return out


def usb_port_of(dev):
    """The sysfs port path of a pyusb device: bus-port.port..."""
    return f"{dev.bus}-" + ".".join(str(p) for p in dev.port_numbers)


def scope_vendor(devs, port_of=usb_port_of):
    """pyusb devices restricted to the selected K2."""
    port = current()
    return list(devs) if port is None else [d for d in devs if port_of(d) == port]


def absent_message():
    """Why a scoped open finds nothing: the selected port has no K2 (the others are listed)."""
    port = current()
    return f"no K2 on USB port {port} (--k2 / {ENV}); the K2s on this PC:\n{listing(list_k2s())}"


def refuse_if_several(count, what="HID devices"):
    """The open-time guard for callers that never went through apply(): several K2s, nothing selected."""
    if count > 1 and current() is None and selector() is None:
        raise AmbiguousK2(f"{count} K2 {what} found and none selected: pass --k2 <id> or set {ENV}=<id>:\n"
                          f"{listing(list_k2s())}")


def cdc_port(port=None):
    """/dev/ttyACMn of the selected K2's shell (sysfs, so it follows a re-enumeration), None when it has none."""
    port = port or current()
    if port is None:
        return None
    for k in list_k2s():
        if k["port"] == port and k["tty"]:
            return k["tty"][0]
    return None


def shell_port():
    """The tty of the K2 to talk to over the shell: the selected one's, else the only one's; NoSuchK2 without one, AmbiguousK2 with
    several and none selected. A tool's default port: /dev/ttyACM0 may be another K2 (or another device)."""
    port = current()
    if port is None:
        k2s = list_k2s()
        if len(k2s) > 1:
            raise AmbiguousK2(f"{len(k2s)} K2s on this PC and none selected: pass --k2 <id> or set {ENV}=<id>:\n{listing(k2s)}")
        port = k2s[0]["port"] if k2s else None
    tty = cdc_port(port) if port else None
    if not tty:
        raise NoSuchK2(f"no K2 shell port (tty){f' on USB port {port}' if port else ''}")
    return tty


# ---- the command line ----

def _ping(port):
    """(firmware version, HW revision or None) of the app K2 on `port`, or why it did not answer in the version's place."""
    here = os.path.dirname(os.path.abspath(__file__))
    env = dict(os.environ, **{ENV: port})
    try:
        r = subprocess.run([sys.executable, os.path.join(here, "k2_remote.py"), "--json", "ping"], env=env,
                           capture_output=True, text=True, timeout=8)
    except subprocess.TimeoutExpired:
        return "no answer", None
    if r.returncode == 2 and "K2 busy" in r.stderr:
        return "busy (another tool holds it)", None
    try:
        info = json.loads(r.stdout)
        return info.get("version") or "no version", info.get("hw")
    except (ValueError, AttributeError):
        return "no answer", None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    pl = sub.add_parser("list", help="every K2 on the USB bus")
    pl.add_argument("--json", action="store_true")
    pl.add_argument("--ping", action="store_true", help="ask each app K2 for its firmware version and HW revision (takes its lock briefly)")
    pf = sub.add_parser("free", help="exit 0 when no tool holds the K2 and no other program has it open (the check before a flash or a run)")
    add_argument(pf)
    pr = sub.add_parser("resolve", help="print the port path a selector names")
    add_argument(pr)
    a = ap.parse_args(argv)
    if a.cmd == "list":
        k2s = list_k2s()
        if a.ping:
            for k in k2s:
                k["fw"], k["hw"] = _ping(k["port"]) if k["mode"] == "app" else (None, None)
        if a.json:
            print(json.dumps(k2s, indent=1))
        else:
            print("\n".join(describe(k, k.get("fw"), k.get("hw")) for k in k2s) or "no K2 on the USB bus")
        return 0
    try:
        port = apply(a.k2)
    except K2SelectError as e:
        print(e, file=sys.stderr)
        return 2
    if a.cmd == "resolve":
        print(port or "")
        return 0 if port else 1
    who = k2_lock.probe(port)
    if who:
        print(f"busy: {who}")
        return 1
    opened = [f"{who} has the K2 on {k['port']} open" for k in list_k2s() if port in (None, k["port"]) for who in holders(k)]
    if opened:
        print(f"busy: {'; '.join(opened)} (a browser: disconnect the K2 or close its tab)")
        return 1
    print(f"free: {port or 'the K2'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
