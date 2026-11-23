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


def agent():
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "session/prompt":
            prompt_id = request["id"]
            continue
        if method == "session/cancel":
            time.sleep(0.9)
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


def get_output(fd, duration, marker=None):
    output = bytearray()
    deadline = time.monotonic() + duration
    while (remaining := deadline - time.monotonic()) > 0:
        if not select.select([fd], [], [], remaining)[0]:
            break
        try:
            data = os.read(fd, 65536)
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            break
        if not data:
            break
        output.extend(data)
        if marker is not None and b"\0" in output.partition(marker)[2]:
            break
    if marker is not None:
        assert b"\0" in output.partition(marker)[2], f"Missing {marker!r} in {output[-3000:]!r}"
    return bytes(output)


def check_frame(fd, marker):
    output = get_output(fd, 4, marker)
    frame = next(part for part in output.split(b"\0") if marker in part)
    prefix, begin, payload = frame.rpartition(SYNC_BEGIN)
    assert begin and prefix.count(SYNC_BEGIN) == prefix.count(SYNC_END), frame
    assert payload.startswith(HIDE_CURSOR) and payload.endswith(SYNC_END), frame
    assert marker in payload and SHOW_CURSOR in payload, frame
    assert re.findall(rb"\x1b\[(\d+) q", payload) == [b"2"], frame
    assert payload.count(SYNC_END) == 1, frame


def check_animation(fd, row, column, glyphs):
    output = get_output(fd, 0.5)
    sgr = rb"(?:\x1b\[[0-9;]+m)*"
    glyph = b"(" + b"|".join(re.escape(char.encode()) for char in glyphs) + b")"
    position = re.escape(f"\x1b[{row};{column}H".encode())
    update = re.compile(re.escape(SYNC_BEGIN) + rb"\x1b7" + position + sgr + glyph + sgr + rb"\x1b8"
                        + re.escape(SYNC_END))
    matches = list(update.finditer(output))
    assert output == b"".join(match[0] for match in matches), output
    assert len({match[1] for match in matches}) >= 2, output


def test(executable, spinner):
    glyphs = {"braille": "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏", "line": "|/-\\", "circle": "◐◓◑◒"}[spinner]
    with TemporaryDirectory(prefix="mitten-spinner-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        (config / "config.yml").write_text(f"spinner-type: {spinner}\n", encoding="utf-8")
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 22, 89)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            os.execve(executable, command, dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory))
        try:
            check_frame(fd, b"Ready")
            os.write(fd, b"probe\r")
            check_frame(fd, b"Running")
            check_animation(fd, 22, 1, glyphs)

            set_size(fd, 17, 50)
            check_frame(fd, b"Running")
            check_animation(fd, 17, 1, glyphs)

            os.write(fd, b"next draft")
            check_frame(fd, b"next draft")
            os.write(fd, b"\x03")
            check_frame(fd, b"C-c again stops the turn")
            os.write(fd, b"\x07")
            check_frame(fd, b"Running")
            os.write(fd, b"\x03\x03")
            check_frame(fd, b"Cancelling")
            check_animation(fd, 17, 1, glyphs)
            check_frame(fd, b"Ready")
            assert get_output(fd, 0.3) == b""

            os.write(fd, b"\x1bx")
            check_frame(fd, b"Local command")
            os.write(fd, b"\x1b")
            check_frame(fd, b"next draft")

            os.write(fd, b"\x18\x03")
            get_output(fd, 4, b"\x1b[?1049l")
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
