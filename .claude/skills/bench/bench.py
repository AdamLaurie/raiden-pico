#!/usr/bin/env python3
"""bench.py — pin this Claude Code session to ONE Raiden Pico board.

When several Raiden Picos are connected, this records exactly one as the session's
board so no flash / test / serial command can accidentally hit another. The pin is
the board's IMMUTABLE 16-hex chip serial; it is resolved to the live
/dev/serial/by-id path on demand, so the pin survives both alias renames and
ttyACM renumbering.

Usage:
  bench.py set <alias|serial>   Pin a board (by alias, full serial, or serial substring).
  bench.py status               Show the current pin and where it resolves now.
  bench.py env                  Print `export RAIDEN_PORT=... RAIDEN_FLASH_PORT=...`.
  bench.py run <cmd...>         Run <cmd> with RAIDEN_PORT/RAIDEN_FLASH_PORT set to the pin.
  bench.py off                  Clear the pin.

The pin lives in `.raiden-bench` at the repo root (git-ignored).
"""
import glob
import os
import re
import subprocess
import sys

_root = subprocess.run(["git", "rev-parse", "--show-toplevel"],
                       capture_output=True, text=True).stdout.strip()
ROOT = _root or os.getcwd()
PIN = os.path.join(ROOT, ".raiden-bench")
LINK_RE = re.compile(r"usb-Raiden_Pico_(?P<alias>.+)_(?P<serial>[0-9A-Fa-f]{16})-if00$")


def boards():
    """serial -> (alias, by-id path) for every connected Raiden."""
    out = {}
    for link in sorted(glob.glob("/dev/serial/by-id/usb-Raiden_Pico_*-if00")):
        m = LINK_RE.search(os.path.basename(link))
        if m:
            out[m.group("serial")] = (m.group("alias"), link)
    return out


def _connected_str(b):
    return ", ".join(f"{a} ({s})" for s, (a, _) in b.items()) or "(none connected)"


def resolve(tok):
    """Resolve an alias / serial / serial-substring to exactly one serial, or exit."""
    b = boards()
    if tok in b:                                   # exact serial
        return tok
    by_alias = [s for s, (a, _) in b.items() if a == tok]
    if len(by_alias) == 1:
        return by_alias[0]
    if len(by_alias) > 1:
        sys.exit(f"bench: alias '{tok}' is ambiguous: {by_alias}")
    if len(tok) >= 4:                              # serial substring
        sub = [s for s in b if tok.lower() in s.lower()]
        if len(sub) == 1:
            return sub[0]
        if len(sub) > 1:
            sys.exit(f"bench: serial '{tok}' is ambiguous: {sub}")
    sys.exit(f"bench: no connected Raiden matches '{tok}'. Connected: {_connected_str(b)}")


def path_for(serial):
    return boards().get(serial, (None, None))[1]


def read_pin():
    try:
        with open(PIN) as f:
            return f.read().strip() or None
    except FileNotFoundError:
        return None


def _describe(serial):
    p = path_for(serial)
    if not p:
        return f"bench pinned: serial {serial} — NOT currently connected"
    alias, _ = boards()[serial]
    return (f"bench pinned: {alias} (serial {serial})\n"
            f"  live port: {os.path.realpath(p)}\n"
            f"  by-id    : {p}")


def cmd_set(tok):
    s = resolve(tok)
    with open(PIN, "w") as f:
        f.write(s + "\n")
    print(_describe(s))


def cmd_status():
    s = read_pin()
    print(_describe(s) if s else "bench: not pinned (session may target any board)")


def _require_live_port():
    s = read_pin()
    if not s:
        sys.exit("bench: not pinned; run `bench.py set <alias|serial>` first")
    p = path_for(s)
    if not p:
        sys.exit(f"bench: pinned board {s} is not currently connected")
    return p


def cmd_env():
    p = _require_live_port()
    print(f"export RAIDEN_PORT={p}")
    print(f"export RAIDEN_FLASH_PORT={p}")


def cmd_run(args):
    p = _require_live_port()
    env = dict(os.environ, RAIDEN_PORT=p, RAIDEN_FLASH_PORT=p)
    sys.exit(subprocess.call(args, env=env))


def cmd_off():
    try:
        os.remove(PIN)
        print("bench: unpinned")
    except FileNotFoundError:
        print("bench: was not pinned")


def main():
    if len(sys.argv) < 2:
        cmd_status()
        return
    c = sys.argv[1]
    if c == "set" and len(sys.argv) >= 3:
        cmd_set(sys.argv[2])
    elif c in ("status", "get"):
        cmd_status()
    elif c == "env":
        cmd_env()
    elif c == "run" and len(sys.argv) >= 3:
        cmd_run(sys.argv[2:])
    elif c in ("off", "clear"):
        cmd_off()
    else:
        sys.exit("usage: bench.py set <alias|serial> | status | env | run <cmd...> | off")


if __name__ == "__main__":
    main()
