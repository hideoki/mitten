import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import struct
import sys
import termios
from tempfile import TemporaryDirectory
import time

SYNC_BEGIN = b"\x1b[?2026h"
SYNC_END = b"\x1b[?2026l"
HIDE_CURSOR = b"\x1b[?25l"
SHOW_CURSOR = b"\x1b[?25h"
SGR = rb"\x1b\[[0-9;]+m"
PROMPT_STYLE = b"\x1b[1m\x1b[96m\x1b[49m"
MONOCHROME_PROMPT_STYLE = b"\x1b[1m"
COLOR_SGR = rb"\x1b\[(?:3[0-7]|4[0-7]|9[0-7]|10[0-7]|[34]8;[0-9;]+)m"


def agent():
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "session/prompt":
            prompt_id = request["id"]
            continue
        if method == "session/cancel":
            wait_for_file("finish-cancel", timeout=10)
            response = {"id": prompt_id, "result": {"stopReason": "cancelled"}}
        elif method == "initialize":
            response = {"id": request["id"], "result": {"protocolVersion": 1}}
        elif method == "session/new":
            response = {"id": request["id"], "result": {"sessionId": "spinner-test"}}
        else:
            raise AssertionError(method)
        print(json.dumps({"jsonrpc": "2.0", **response}), flush=True)


def set_size(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def wait_for_file(name, timeout=5):
    deadline = time.monotonic() + timeout
    path = Path(name)
    while not path.exists():
        assert time.monotonic() < deadline, name
        time.sleep(0.01)


def read_output(fd, deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0 or not select.select([fd], [], [], remaining)[0]:
        return b""
    try:
        return os.read(fd, 65536)
    except OSError as error:
        if error.errno != errno.EIO:
            raise
        return b""


def get_output(fd, duration, marker=None):
    output = bytearray()
    deadline = time.monotonic() + duration
    while data := read_output(fd, deadline):
        output.extend(data)
        if marker is not None and b"\0" in output.partition(marker)[2]:
            break
    if marker is not None:
        assert b"\0" in output.partition(marker)[2], f"Missing {marker!r} in {output[-3000:]!r}"
    return bytes(output)


class TerminalOutput:
    def __init__(self, fd):
        self.fd = fd
        self.pending = bytearray()

    def wait_for_file(self, path, timeout=5):
        deadline = time.monotonic() + timeout
        while not path.exists():
            now = time.monotonic()
            assert now < deadline, path
            # Keep the application writing to the PTY while waiting for its side effect.
            self.pending.extend(read_output(self.fd, min(now + 0.01, deadline)))

    def read_through(self, delimiter, deadline, *, after=b""):
        while True:
            start = self.pending.find(after)
            if start != -1:
                end = self.pending.find(delimiter, start + len(after))
                if end != -1:
                    end += len(delimiter)
                    output = bytes(self.pending[:end])
                    del self.pending[:end]
                    return output
            data = read_output(self.fd, deadline)
            assert data, f"Missing {delimiter!r} after {after!r} in {self.pending[-3000:]!r}"
            self.pending.extend(data)


def check_frame(terminal, marker):
    output = terminal.read_through(b"\0", time.monotonic() + 4, after=marker)
    frame = output[:-1].rsplit(b"\0", 1)[-1]
    prefix, begin, payload = frame.rpartition(SYNC_BEGIN)
    assert begin and prefix.count(SYNC_BEGIN) == prefix.count(SYNC_END), frame
    assert payload.startswith(HIDE_CURSOR) and payload.endswith(SYNC_END), frame
    assert marker in payload and SHOW_CURSOR in payload, frame
    assert re.findall(rb"\x1b\[(\d+) q", payload) == [b"2"], frame
    assert payload.count(SYNC_END) == 1, frame
    return payload


def check_prompt_frame(terminal, marker, glyphs, prompt_style, *, input_height=1):
    frame = check_frame(terminal, marker)
    rows = frame.split(b"\r\n")
    prompt = rows[-1 - input_height]
    assert prompt.startswith(tuple(prompt_style + char.encode() for char in glyphs)), prompt
    if prompt_style == MONOCHROME_PROMPT_STYLE:
        assert not re.search(COLOR_SGR, frame), frame
        assert b"\x1b[7m" in rows[-1], rows[-1]
    status = re.sub(SGR, b"", rows[-1])
    assert not status.startswith(tuple((char + " ").encode() for char in glyphs)), status


def check_animation(terminal, row, column, glyphs, prompt_style):
    glyph = b"(" + b"|".join(re.escape(char.encode()) for char in glyphs) + b")"
    position = re.escape(f"\x1b[{row};{column}H".encode())
    update = re.compile(re.escape(SYNC_BEGIN) + rb"\x1b7" + position + re.escape(prompt_style)
                        + glyph + rb"(?:" + SGR + rb")*\x1b8"
                        + re.escape(SYNC_END))
    seen = set()
    deadline = time.monotonic() + 4
    while len(seen) < 2:
        assert time.monotonic() < deadline, f"Spinner at {row}:{column} did not animate: {seen!r}"
        frame = terminal.read_through(SYNC_END, deadline)
        match = update.fullmatch(frame)
        assert match, f"Unexpected spinner update at {row}:{column}: {frame!r}"
        seen.add(match[1])


def test(executable, spinner, palette="color"):
    glyphs = {"braille": "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏", "line": "|/-\\", "circle": "◐◓◑◒"}[spinner]
    monochrome = palette == "monochrome"
    prompt_style = MONOCHROME_PROMPT_STYLE if monochrome else PROMPT_STYLE
    with TemporaryDirectory(prefix="mitten-spinner-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        (config / "config.yml").write_text(f"spinner-type: {spinner}\n", encoding="utf-8")
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 22, 89)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            env = dict(os.environ, TERM="xterm-256color", NO_COLOR="1" if monochrome else "", XDG_CONFIG_HOME=directory,
                       XDG_STATE_HOME=str(Path(directory, "state")))
            os.execve(executable, command, env)
        try:
            terminal = TerminalOutput(fd)
            check_prompt_frame(terminal, b"Ready", "›", prompt_style)
            os.write(fd, b"probe\r")
            check_prompt_frame(terminal, b"Running", glyphs, prompt_style)
            check_animation(terminal, 21, 1, glyphs, prompt_style)

            set_size(fd, 17, 50)
            check_prompt_frame(terminal, b"Running", glyphs, prompt_style)
            check_animation(terminal, 16, 1, glyphs, prompt_style)

            os.write(fd, b"\x18b")
            output = terminal.read_through(b"\0", time.monotonic() + 4, after=b"Open buffers")
            picker = re.sub(SGR, b"", output)
            assert any(("* spinner-test  Running " + glyph).encode() in picker for glyph in glyphs), output
            os.write(fd, b"\x1b")
            check_prompt_frame(terminal, b"Type a prompt", glyphs, prompt_style)

            os.write(fd, b"next draft\nsecond line")
            check_prompt_frame(terminal, b"second line", glyphs, prompt_style, input_height=2)
            check_animation(terminal, 15, 1, glyphs, prompt_style)
            os.write(fd, b"\x03")
            check_frame(terminal, b"C-c bindings")
            os.write(fd, b"\x07")
            check_frame(terminal, b"Running")
            os.write(fd, b"\x03\x03")
            check_prompt_frame(terminal, b"Cancelling", glyphs, prompt_style, input_height=2)
            check_animation(terminal, 15, 1, glyphs, prompt_style)
            Path(directory, "finish-cancel").touch()
            check_prompt_frame(terminal, b"Ready", "›", prompt_style, input_height=2)
            assert not terminal.pending, terminal.pending
            idle_output = read_output(fd, time.monotonic() + 0.3)
            assert not idle_output, idle_output

            os.write(fd, b"\x1bx")
            check_frame(terminal, b"Local command")
            os.write(fd, b"\x1b")
            check_frame(terminal, b"next draft")

            os.write(fd, b"\x18\x03")
            terminal.read_through(b"\0", time.monotonic() + 4, after=b"\x1b[?1049l")
        except BaseException:
            os.kill(child, signal.SIGKILL)
            raise
        finally:
            _, status = os.waitpid(child, 0)
            os.close(fd)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status


if __name__ == "__main__":
    if sys.argv[1:] == ["--agent"]:
        agent()
    else:
        test(*sys.argv[1:])
