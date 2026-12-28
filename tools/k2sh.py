#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""k2sh: an interactive terminal for the K2 over every k2_remote subcommand plus the CDC debug shell.

    python3 tools/k2sh.py                  # prompt "k2> ", readline editing, history in ~/.k2sh_history, Tab completion
    python3 tools/k2sh.py -c 'state; pdos' # run and exit

Lines: a k2_remote subcommand (in-process, its own argparse), "help [cmd]", ":json" (toggle --json),
"watch [-n secs] <cmd>" (repeat until Ctrl-C), "!<line>" or "sh <line>" (the shell words), "exit". ";" separates commands.
Each remote command opens the link and takes the device lock for itself, so other tools run between commands and a
rebooted K2 is picked up by the next command.
The shell words (state, fc, vooc, twin, log, stream, ...) run on the host (k2sh_words) over remote ids; only the lab words
(a K2_LAB=1 build) still go to the CDC port, which otherwise carries the log and the stream.
"""
import argparse
import glob
import os
import shlex
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import k2_remote  # noqa: E402
import k2_select  # noqa: E402
import k2sh_words  # noqa: E402
import logdb  # noqa: E402

HISTORY = os.path.expanduser("~/.k2sh_history")
HISTORY_LEN = 2000
CDC_WORDS = ("help", "state", "diag", "mem", "log", "on", "off", "pd", "fc", "stop", "trace", "stream", "twin", "reset",
             "trigger", "confirm", "status", "run", "cancel", "list", "all", "power", "vooc", "predict", "learn", "identify",
             "sniff", "inline", "rename", "delete", "dry", "old")
# First lab words (K2_LAB=1 CDC shell) after which the session may hold D+/D-, CC or a PD contract: closing resets them (5 V).
CDC_DRIVES = frozenset(("dp", "dm", "cc", "pd", "sniff", "ufcs", "lab", "pdstress"))
CDC_ACTIONS = frozenset(("log", "stream", "trace"))   # their output (log lines, stream stats) arrives on the CDC port
LOG_PORT_GREETING = "open-k2 log port"   # src/core/shell_hw_hot.cpp, a build without the CDC parser (K2_LAB=0)
LEASE_KEEPALIVE_S = 10.0   # the firmware lease is 30 s by default: any request refreshes it
SHELL_WORDS = ("help", "watch", "sh", ":json", "exit", "quit")


def split_commands(line):
    """Split on ';' outside quotes; empty parts dropped."""
    parts, cur, quote = [], [], None
    for ch in line:
        if quote:
            quote = None if ch == quote else quote
        elif ch in "'\"":
            quote = ch
        elif ch == ";":
            parts.append("".join(cur))
            cur = []
            continue
        cur.append(ch)
    parts.append("".join(cur))
    return [p.strip() for p in parts if p.strip()]


def parse_watch(argv):
    """watch [-n secs] <cmd...> -> (secs, cmd argv). Raises ValueError on a bad line."""
    secs = 2.0
    if argv[:1] == ["-n"]:
        if len(argv) < 2:
            raise ValueError("watch: -n needs seconds")
        try:
            secs = float(argv[1])
        except ValueError:
            raise ValueError(f"watch: not a number of seconds: {argv[1]!r}") from None
        if secs <= 0:
            raise ValueError("watch: seconds must be > 0")
        argv = argv[2:]
    if not argv:
        raise ValueError("usage: watch [-n secs] <cmd>")
    return secs, argv


def parser_tree(parser):
    """{word: subtree} from an argparse parser; '' maps to the parser's own --options and choices lists."""
    node = {"": {"options": [], "choices": []}, "_parser": parser, "_help": {}}
    for act in parser._actions:
        if isinstance(act, argparse._SubParsersAction):
            for ca in act._choices_actions:
                node["_help"][ca.dest] = ca.help or ""
            for name, sp in act.choices.items():
                node[name] = parser_tree(sp)
        elif act.option_strings:
            node[""]["options"] += [o for o in act.option_strings if o.startswith("--")]
        elif act.choices:
            node[""]["choices"] += [str(c) for c in act.choices]
    return node


def complete_words(tree, words, text):
    """Candidates for the word being typed (text) after the complete words before it."""
    if words and words[0].startswith("!") or words[:1] == ["sh"] or (not words and text.startswith("!")):
        pre = "!" if not words and text.startswith("!") else ""
        t = text[len(pre):]
        return [pre + w for w in CDC_WORDS if w.startswith(t)]
    if words[:1] == ["help"]:
        words = words[1:]
    elif words[:1] == ["watch"]:
        words = words[1:]
        if words[:1] == ["-n"]:
            words = words[2:]
    node = tree
    for w in words:
        if w.startswith("-"):
            continue
        if w in node and w and not w.startswith("_"):
            node = node[w]
    subs = [k for k in node if k and not k.startswith("_")]
    pool = subs + node[""]["choices"] + node[""]["options"]
    if node is tree and not words:
        pool += list(SHELL_WORDS)
    if not text.startswith("-"):
        pool = [p for p in pool if not p.startswith("-")]
    return sorted({p for p in pool if p.startswith(text)})


class CdcShell:
    """The CDC debug shell: raw tty opened on first use and kept open; msg#<id> lines decoded via logdb."""

    def __init__(self, opener=None, ports=None, quiet_s=0.3, max_s=5.0):
        self.opener, self.ports = opener, ports
        self.quiet_s, self.max_s = quiet_s, max_s
        self.port, self.drives = None, False
        self.no_parser = False   # the K2 greeted as a log port: a shipping build, lab lines get no answer

    def _open(self):
        if self.port is None:
            if self.ports:
                ports = self.ports()
            elif k2_select.current():   # the selected K2's own port or none: any other ttyACM may be another K2
                ports = [p] if (p := k2_select.cdc_port()) else []
            else:
                ports = sorted(glob.glob("/dev/ttyACM*"))
            if not ports:
                raise OSError("no /dev/ttyACM* of this K2 (its CDC shell): is it in a mode with the shell?")
            if self.opener is None:
                import proto_lab
                self.opener = proto_lab.SerialPort
            self.port = self.opener(ports[0])
        return self.port

    def run(self, line, out=print):
        """Send one line; True when the K2 answered (a shipping build has no CDC parser and stays silent)."""
        port = self._open()
        word = line.split()[0] if line.split() else ""
        self.drives = self.drives or word in CDC_DRIVES
        port.write(line.encode() + b"\r")
        return self.drain(out)

    def drain(self, out=print):
        """Print what the port sends until it goes quiet; True when there was any."""
        port = self._open()
        buf, end, quiet = b"", time.monotonic() + self.max_s, time.monotonic() + self.quiet_s
        while time.monotonic() < min(end, quiet):
            chunk = port.read(0.05)
            if chunk:
                buf += chunk
                quiet = time.monotonic() + self.quiet_s
        text = logdb.decode_text(buf.decode("utf-8", "replace").replace("\r\n", "\n"))
        if LOG_PORT_GREETING in text:
            self.no_parser = True
        if text:
            out(text.rstrip("\r\n"))
        return bool(buf)

    def close(self):
        if self.port is not None:
            self.port.close()
            self.port = None


def open_link():
    return k2_remote.RemoteLink(k2_remote.open_transport(), 2.0)


class HostWords:
    """The shell words over remote ids: one link per line (the device lock is held only for it). After a word that leaves
    the output above 5 V (the firmware's dead-man lease arms) keepalive() keeps the lease fresh; close() stops it."""

    def __init__(self, opener=open_link):
        self.opener = opener
        self.lock = threading.Lock()   # one link at a time in this process: k2_lock is re-entrant, so it cannot serialize threads
        self.armed = False
        self.twin_started = False      # a twin run k2sh started: exit cancels it, as closing the old CDC shell did

    def _with_link(self, fn):
        with self.lock:
            link = self.opener()
            try:
                return fn(link)
            finally:
                link.transport.close()

    @staticmethod
    def _call(link):
        def call(cmd, payload):
            try:
                return k2_remote.STATUS_OK, link.call(cmd, payload).payload
            except k2_remote.RemoteError as e:
                return e.status, e.payload
        return call

    def run(self, out, action):
        text = out + self._with_link(lambda link: k2sh_words.run(action, self._call(link)))
        word, a = k2sh_words.decode_action(action)
        if k2sh_words.arms_lease(action):
            self.armed = True
        elif word in ("stop", "pdreset", "fcreset"):
            self.armed = False
        if word == "twin" and a["op"] == k2sh_words.T_RUN and "started" in text:
            self.twin_started = True
        elif word == "twin" and a["op"] == k2sh_words.T_CANCEL:
            self.twin_started = False
        return text

    def keepalive(self):
        """One lease status read while armed (any request refreshes the lease); disarms when the firmware cleared it."""
        if not self.armed:
            return
        try:
            info = self._with_link(lambda link: k2_remote.decode_lease(link.call(k2_remote.CMD_LEASE, b"\x00").payload))
            self.armed = info["armed"]
        except Exception:   # unplugged or busy: the firmware's own lease timeout takes over
            pass

    def close(self):
        """Cancel a twin run k2sh started and stop a lease k2sh armed; True when either was sent."""
        sent = False
        if self.twin_started:
            try:
                self._with_link(lambda link: k2sh_words.run(k2sh_words.parse("twin cancel")[1], self._call(link)))
                sent = True
            except Exception:
                pass
            self.twin_started = False
        if self.armed:
            try:
                self._with_link(lambda link: link.call(k2_remote.CMD_STOP))
                sent = True
            except Exception:
                pass
            self.armed = False
        return sent


class K2Shell:
    def __init__(self, remote=None, cdc=None, out=print, sleep=time.sleep, clear="\x1b[H\x1b[2J", words=None):
        self.remote = remote or k2_remote.main
        self.parser = k2_remote.build_parser()
        self.tree = parser_tree(self.parser)
        self.cdc = cdc or CdcShell()
        self.words = words or HostWords()
        self.out, self.sleep, self.clear = out, sleep, clear
        self.json = False
        self.done = False

    def call_remote(self, argv):
        """One k2_remote command; argparse exits and errors never leave here. Returns the exit code."""
        if self.json and "--json" not in argv:
            argv = ["--json"] + argv
        try:
            with self.words.lock:   # the lease keepalive thread must not open a second link mid-command
                return self.remote(argv) or 0
        except SystemExit as e:
            return e.code if isinstance(e.code, int) else 2
        except KeyboardInterrupt:
            self.out("^C")
            return 130
        except Exception as e:   # a tool bug must not end the session
            self.out(f"error: {type(e).__name__}: {e}")
            return 1

    def help(self, args):
        if not args:
            h = self.tree["_help"]
            width = max(map(len, h))
            self.out("k2sh: help [cmd], :json, watch [-n secs] <cmd>, !<cdc line> / sh <cdc line>, exit; ';' separates")
            for name in sorted(h):
                self.out(f"  {name:<{width}}  {h[name]}")
            return 0
        if args[0] in ("sh", "!"):
            return self.cdc_line("help")
        return self.call_remote(args + ["--help"])

    def cdc_line(self, line):
        """A shell word: on the host over remote ids, or (lab words) on the K2_LAB=1 CDC shell."""
        try:
            out, action = k2sh_words.parse(line)
            if action == k2sh_words.LAB:
                if not self.cdc.run(line, self.out) or self.cdc.no_parser:
                    self.out(k2sh_words.LAB_HINT)
                return 0
            if not action:
                self._print(out)
                return 0 if not out.startswith("err") else 1
            cdc = k2sh_words.decode_action(action)[0] in CDC_ACTIONS
            if cdc:
                self.cdc._open()   # the port first: the log / stream start only with a CDC session
            text = self.words.run(out, action)
            self._print(text)
            if cdc:
                self.cdc.drain(self.out)
            return 1 if any(l.startswith("err") for l in text.split("\r\n")) else 0
        except KeyboardInterrupt:
            self.out("^C")
            return 130
        except OSError as e:
            self.out(f"cdc: {e}")
            return 1
        except Exception as e:   # no K2, a timeout, a short reply: the session goes on
            self.out(f"error: {type(e).__name__}: {e}")
            return 1

    def _print(self, text):
        if text:
            self.out(text.replace("\r\n", "\n").rstrip("\n"))

    def watch(self, argv):
        try:
            secs, cmd = parse_watch(argv)
        except ValueError as e:
            self.out(str(e))
            return 2
        try:
            while True:
                self.out(self.clear + f"every {secs:g} s: {' '.join(cmd)}   (Ctrl-C stops)")
                self.run_one(shlex.join(cmd))
                self.sleep(secs)
        except KeyboardInterrupt:
            return 0

    def run_one(self, part):
        if part.startswith("!"):
            return self.cdc_line(part[1:].strip())
        if part == "sh" or part.startswith("sh "):
            return self.cdc_line(part[2:].strip())
        try:
            argv = shlex.split(part)
        except ValueError as e:
            self.out(f"parse error: {e}")
            return 2
        head = argv[0]
        if head in ("exit", "quit"):
            self.done = True
            return 0
        if head == ":json":
            self.json = not self.json
            self.out(f"json {'on' if self.json else 'off'}")
            return 0
        if head == "help":
            return self.help(argv[1:])
        if head == "watch":
            return self.watch(argv[1:])
        return self.call_remote(argv)

    def run_line(self, line):
        rc = 0
        for part in split_commands(line):
            rc = self.run_one(part)
            if self.done:
                break
        return rc

    def complete(self, text, state, line=None):
        if line is None:
            import readline
            line = readline.get_line_buffer()[:readline.get_endidx()]
        before = line[:len(line) - len(text)]
        try:
            words = shlex.split(split_commands(before + "x")[-1])[:-1] if before.strip() else []
        except ValueError:
            words = before.split()
        hits = complete_words(self.tree, words, text)
        return hits[state] if state < len(hits) else None

    def close(self):
        if self.words.close():
            print("k2sh: k2sh left the output raised or a twin run going: cancel / stop sent (back to 5 V)", file=sys.stderr)
        if self.cdc.port is not None and self.cdc.drives:
            print("k2sh: closing the CDC shell; the K2 resets D+/D-, FC and PD shell overrides (back to 5 V)",
                  file=sys.stderr)
        self.cdc.close()


def interactive(sh):
    try:
        import readline
    except ImportError:
        readline = None
    if readline:
        try:
            readline.read_history_file(HISTORY)
        except OSError:
            pass
        readline.set_history_length(HISTORY_LEN)
        readline.set_completer_delims(" \t;")
        readline.set_completer(sh.complete)
        readline.parse_and_bind("tab: complete")
    quit_ = threading.Event()

    def keepalive():
        while not quit_.wait(LEASE_KEEPALIVE_S):
            sh.words.keepalive()
    threading.Thread(target=keepalive, daemon=True).start()
    try:
        while not sh.done:
            try:
                line = input("k2> ")
            except KeyboardInterrupt:
                print()
                continue
            except EOFError:
                print()
                break
            try:
                sh.run_line(line)
            except KeyboardInterrupt:
                print("^C")
    finally:
        quit_.set()
        if readline:
            try:
                readline.write_history_file(HISTORY)
            except OSError:
                pass


def main(argv=None):
    ap = argparse.ArgumentParser(description="interactive K2 terminal (k2_remote + CDC shell)")
    ap.add_argument("-c", dest="command", help="run these ';'-separated commands and exit")
    k2_select.add_argument(ap)
    a = ap.parse_args(argv)
    rc = k2_select.apply_cli(a, "k2sh")
    if rc:
        return rc
    sh = K2Shell()
    try:
        if a.command is not None:
            return sh.run_line(a.command)
        interactive(sh)
        return 0
    finally:
        sh.close()


if __name__ == "__main__":
    sys.exit(main())
