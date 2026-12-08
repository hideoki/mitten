#!/usr/bin/env python3
"""Inspect and drive a built Mitten in an isolated PTY."""

import argparse
import json
import math
import os
from pathlib import Path
import signal
import sys
import tempfile

sys.dont_write_bytecode = True
from tui_check_agent import SCENARIOS


KEYS = {
    "enter": b"\r", "tab": b"\t", "shift-tab": b"\x1b[Z", "esc": b"\x1b",
    "space": b" ", "backspace": b"\x7f", "delete": b"\x1b[3~",
    "up": b"\x1b[A", "down": b"\x1b[B", "right": b"\x1b[C", "left": b"\x1b[D",
    "home": b"\x1b[H", "end": b"\x1b[F", "page-up": b"\x1b[5~", "page-down": b"\x1b[6~",
}


def key_bytes(name):
    if name in KEYS:
        return KEYS[name]
    if len(name) == 1:
        return name.encode()
    if len(name) == 3 and name.startswith("C-") and "a" <= name[2] <= "z":
        return bytes([ord(name[2]) - ord("a") + 1])
    if name.startswith("M-") and len(name) > 2:
        return b"\x1b" + key_bytes(name[2:])
    raise ValueError(f"unknown key {name!r}")


def dimensions(rows, columns):
    if not (1 <= rows <= 500 and 1 <= columns <= 500):
        raise ValueError("rows and columns must each be between 1 and 500")
    return rows, columns


COMMANDS = """Commands
  send TEXT             Type UTF-8 text, preserving spaces after the first separator
  key KEY [KEY ...]     Send named keys, single characters, or C-a / M-x style chords
  wait TEXT             Wait for visible text in the current screen
  wait-highlight TEXT   Wait for reverse-video text on one row
  screen                Print the current screen as plain text
  cursor                Print cursor row, column, and visibility as JSON
  cell ROW COLUMN       Print the cell's rendered character and attributes as JSON
  resize ROWS COLUMNS   Change the PTY dimensions and wait for a redraw
  stop                  Quit Mitten and exit the tool (also done at stdin EOF)
"""


def interact(session):
    screen = session.screen
    for line in sys.stdin:
        command, _, argument = line.rstrip("\r\n").partition(" ")
        if not command or command.startswith("#"):
            continue
        if command == "stop" and not argument:
            return
        if command == "send" and argument:
            session.send(argument.encode())
        elif command == "key" and argument.split():
            session.send(b"".join(map(key_bytes, argument.split())))
        elif command == "wait" and argument:
            session.wait(lambda: argument in screen.text(), repr(argument))
        elif command == "wait-highlight" and argument:
            session.wait(lambda: screen.highlighted(argument), f"highlighted {argument!r}")
        elif command == "resize":
            session.resize(*dimensions(*map(int, argument.split())))
        elif command == "help" and not argument:
            print(COMMANDS, end="", flush=True)
        elif command in {"screen", "cursor", "cell"}:
            with session.changed:
                session.wait(lambda: True, "a complete screen")
                if command == "screen" and not argument:
                    output = screen.text()
                elif command == "cursor" and not argument:
                    cursor = screen.cursor
                    output = json.dumps({"row": cursor.y + 1, "column": min(cursor.x + 1, screen.columns),
                                         "visible": not cursor.hidden})
                elif command == "cell":
                    row, column = map(int, argument.split())
                    if not (1 <= row <= screen.lines and 1 <= column <= screen.columns):
                        raise ValueError("cell coordinates are outside the screen")
                    output = json.dumps(screen.buffer[row - 1][column - 1]._asdict(), ensure_ascii=False)
                else:
                    raise ValueError(f"unexpected argument to {command}")
            print(output, flush=True)
        else:
            raise ValueError(f"invalid command: {line.rstrip()!r} (see help)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=COMMANDS,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mitten", type=Path, help="path to the built Mitten executable")
    parser.add_argument("--scenario", choices=SCENARIOS, default="message")
    parser.add_argument("--acp-version", type=int, choices=(1, 2), default=2)
    parser.add_argument("--rows", type=int, default=27)
    parser.add_argument("--columns", type=int, default=100)
    parser.add_argument("--timeout", type=float, default=5, help="seconds per input or wait (default: 5)")
    parser.add_argument("--raw-log", type=Path, help="retain PTY bytes in this new file (default: a temporary file)")
    args = parser.parse_args()
    try:
        dimensions(args.rows, args.columns)
    except ValueError as error:
        parser.error(str(error))
    args.mitten = args.mitten.resolve()
    if not args.mitten.is_file() or not os.access(args.mitten, os.X_OK):
        parser.error(f"not executable: {args.mitten}")
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be positive and finite")
    if args.scenario == "form" and args.acp_version != 2:
        parser.error("the form scenario requires ACP v2")

    try:
        from tui_check_terminal import Session
    except ModuleNotFoundError as error:
        if error.name != "pyte":
            raise
        parser.exit(1, "tui_check requires pyte. Install it with: python -m pip install pyte==0.8.2\n")

    def interrupt(signum, _frame):
        raise KeyboardInterrupt(signal.Signals(signum).name)

    for signum in (signal.SIGHUP, signal.SIGTERM):
        signal.signal(signum, interrupt)
    raw_path = args.raw_log
    try:
        raw = (args.raw_log.open("xb", buffering=0) if args.raw_log else
               tempfile.NamedTemporaryFile(prefix="mitten-pty-", suffix=".log", delete=False, buffering=0))
        with raw, tempfile.TemporaryDirectory(prefix="mitten-tui-check-") as directory:
            raw_path = raw.name
            session = Session(args, Path(directory), raw)
            try:
                session.wait(lambda: "Tab scope" in session.screen.text(), "session switcher")
                session.send(b"\r")
                session.wait(lambda: session.screen.highlighted("Create session"), "session settings")
                session.send(b"\r")
                session.wait(lambda: session.screen.ready() and "Session settings" not in session.screen.text(),
                             "Mitten to be ready")
                interact(session)
            finally:
                status = session.close()
            if status or session.reader_error:
                raise RuntimeError(f"Mitten exit status {status}; PTY reader error: {session.reader_error}")
    except (OSError, TypeError, ValueError, RuntimeError, KeyboardInterrupt) as error:
        print(f"tui_check: {error or type(error).__name__}\nRaw PTY log: {raw_path}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
