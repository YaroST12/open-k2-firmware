# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Exclusive, re-entrant lock for the K2 USB device, shared by every host tool.

Two K2s on one PC are told apart by tools/k2_select.py (--k2 <id> / K2_DEVICE=<id>). The lock follows it:
  - K2 selected: the tool holds /tmp/k2-device-<port path>.lock exclusively AND /tmp/k2-device.lock shared. Tools on
    different K2s coexist (shared + shared); two tools on the same K2 exclude each other.
  - nothing selected (an old-style tool, or K2_DEVICE=any): it holds /tmp/k2-device.lock exclusively, so it waits for
    every per-K2 holder and keeps them all out: it may be driving either K2.
  A check before touching K2 <id> by hand:  python3 tools/k2_select.py free --k2 <id>
  (flock -n /tmp/k2-device.lock true still reads "busy" while any per-K2 tool runs: conservative, never wrong.)
K2_LOCK_FILE overrides the global file (tests); the per-K2 files sit next to it.

flock(2); the exclusive holder writes its pid and command line into its file so a waiting process can say who is in
the way. Re-entrant inside one process (depth counter per lock). A child process of a holder inherits the lock through
K2_LOCK_OWNER_PID (see child_env); the variable is honoured only while the file of the lock in question still names
that live pid. Wait: default 120 s, env K2_LOCK_WAIT.
"""
import contextlib
import fcntl
import glob
import os
import sys
import time

DEFAULT_WAIT_S = 120.0
_AUTO = object()
_held = {}     # key (port path, None = the global lock) -> [fd or None (inherited), depth, took the shared global lock]
_stack = []    # keys in acquire order: release() undoes the last
_gshared = [None, 0]   # the shared fd on the global file and how many per-K2 holds of this process use it


class DeviceLockTimeout(RuntimeError):
    pass


def lock_path(key=None):
    base = os.environ.get("K2_LOCK_FILE", "/tmp/k2-device.lock")
    if key is None:
        return base
    return os.path.join(os.path.dirname(base), f"k2-device-{key}.lock")


def default_wait():
    try:
        return float(os.environ.get("K2_LOCK_WAIT", DEFAULT_WAIT_S))
    except ValueError:
        return DEFAULT_WAIT_S


def _cmdline(pid):
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return f.read().replace(b"\0", b" ").decode("utf-8", "replace").strip()
    except OSError:
        return ""


def _holder(path):
    """(pid, cmdline) recorded in the lock file, or (None, "")."""
    try:
        with open(path) as f:
            first, _, rest = f.read().partition("\n")
        return int(first), rest.strip()
    except (OSError, ValueError):
        return None, ""


def _alive(pid):
    try:
        os.kill(pid, 0)
    except PermissionError:
        return True
    except OSError:
        return False
    return True


def _who(path, key):
    """Who is in the way on this lock file, in words."""
    pid, cmd = _holder(path)
    if pid and _alive(pid) and _cmdline(pid):
        return f"held by pid {pid}: {cmd}"
    if key is None:    # the global file: shared holders write nothing, so name the per-K2 holders
        found = []
        for p in sorted(glob.glob(os.path.join(os.path.dirname(path), "k2-device-*.lock"))):
            hp, hc = _holder(p)
            if hp and _alive(hp):
                found.append(f"{os.path.basename(p)[len('k2-device-'):-len('.lock')]}: pid {hp}: {hc}")
        if found:
            return "held by tools on a selected K2 (" + "; ".join(found) + ")"
    return "held by another process"


def _inherited(path):
    owner = os.environ.get("K2_LOCK_OWNER_PID")
    if not owner or not owner.isdigit():
        return False
    pid, _ = _holder(path)
    if pid != int(owner):
        return False
    return _alive(pid)


def child_env(env=None):
    """Environment for a subprocess that may use the K2 while this process holds the lock."""
    env = dict(os.environ if env is None else env)
    env["K2_LOCK_OWNER_PID"] = str(os.getpid())
    return env


def _key():
    """The port path of the selected K2, None when nothing is selected (the global lock)."""
    if not os.environ.get("K2_DEVICE", "").strip():
        return None          # the common old-style case: no sysfs, no import
    import k2_select
    return k2_select.lock_key()


def _take(path, key, exclusive, deadline, wait_s, report, record):
    """flock path (waiting until deadline); the fd. record: write this process into the file."""
    fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o666)
    try:
        os.chmod(path, 0o666)
    except OSError:
        pass
    told = False
    while True:
        try:
            fcntl.flock(fd, (fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH) | fcntl.LOCK_NB)
            break
        except OSError:
            who = _who(path, key)
            if time.monotonic() >= deadline:
                os.close(fd)
                raise DeviceLockTimeout(f"gave up after {wait_s:g} s waiting for the K2 ({who})")
            if not told:
                report(f"waiting for the K2 ({who})")
                told = True
            time.sleep(0.1)
    if record:
        os.ftruncate(fd, 0)
        os.write(fd, f"{os.getpid()}\n{_cmdline(os.getpid())}\n".encode())
    return fd


def acquire(wait_s=None, report=None, device=_AUTO):
    """Lock the K2 selected by K2_DEVICE (device=None forces the global lock, a port path forces that K2's)."""
    key = _key() if device is _AUTO else device
    if key in _held:
        _held[key][1] += 1
        _stack.append(key)
        return
    path = lock_path(key)
    if _inherited(path):
        _held[key] = [None, 1, False]     # nothing of ours to unlock
        _stack.append(key)
        return
    wait_s = default_wait() if wait_s is None else wait_s
    report = report or (lambda m: print(m, file=sys.stderr, flush=True))
    deadline = time.monotonic() + wait_s
    fd = _take(path, key, True, deadline, wait_s, report, True)
    shared = False
    if key is not None and None not in _held and not _inherited(lock_path(None)):   # an exclusive global hold covers it
        try:
            if _gshared[0] is None:
                _gshared[0] = _take(lock_path(None), None, False, deadline, wait_s, report, False)
            _gshared[1] += 1
            shared = True
        except BaseException:
            try:
                os.ftruncate(fd, 0)
            finally:
                os.close(fd)
            raise
    _held[key] = [fd, 1, shared]
    _stack.append(key)


def release():
    if not _stack:
        return
    key = _stack.pop()
    ent = _held[key]
    ent[1] -= 1
    if ent[1]:
        return
    del _held[key]
    if ent[0] is not None:
        try:
            os.ftruncate(ent[0], 0)
        finally:
            os.close(ent[0])      # closing drops the flock
    if ent[2]:
        _gshared[1] -= 1
        if _gshared[1] == 0:
            os.close(_gshared[0])
            _gshared[0] = None


@contextlib.contextmanager
def hold(wait_s=None, report=None, device=_AUTO):
    if device is _AUTO:
        acquire(wait_s, report)
    else:
        acquire(wait_s, report, device)
    try:
        yield
    finally:
        release()


def _open_try(path, op):
    fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o666)
    try:
        fcntl.flock(fd, op | fcntl.LOCK_NB)
    except OSError:
        os.close(fd)
        raise
    return fd


def probe(key=None):
    """None when the K2 (port path; None = the selected one, else the global lock) is free right now, else who holds
    it. Takes and drops the lock without recording itself."""
    if key is None:
        key = _key()
    fds = []
    try:
        try:
            fds.append(_open_try(lock_path(key), fcntl.LOCK_EX))
        except OSError:
            return _who(lock_path(key), key)
        if key is not None:
            try:
                fds.append(_open_try(lock_path(None), fcntl.LOCK_SH))
            except OSError:
                return _who(lock_path(None), None)
        return None
    finally:
        for fd in fds:
            os.close(fd)
