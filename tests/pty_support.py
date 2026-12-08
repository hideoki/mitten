"""Terminal I/O and process helpers for the PTY scenarios."""

from contextlib import contextmanager
import errno
import fcntl
import os
from pathlib import Path
import pty
import re
import select
import signal
import struct
import termios
import time

ENTER_SCREEN = b"\x1b[?1049h"
LEAVE_SCREEN = b"\x1b[?1049l"
SYNC_BEGIN = b"\x1b[?2026h"
SYNC_END = b"\x1b[?2026l"
HIDE_CURSOR = b"\x1b[?25l"
SHOW_CURSOR = b"\x1b[?25h"
WHITE_CURSOR = b"\x1b]12;#ffffff\x1b\\"
RESET_CURSOR_COLOR = b"\x1b]112\x1b\\"
SGR = rb"\x1b\[[0-9;]+m"
ANSI_CSI = rb"\x1b\[[0-?]*[ -/]*[@-~]"
# A running separator contains four bold cells. A ready separator is one dim, uninterrupted run.
RUNNING = b"\x1b[1m" + "────".encode()
READY = re.compile(rb"Ready|\r\n(?![^\r\n]*" + re.escape(RUNNING) + rb")[^\r\n]*\x1b\[2m" + "─".encode() + rb"[^\r\n]*\r+\n")


def highlighted_text(label):
    other_style = rb"(?:(?!\x1b\[(?:0|27)m)" + SGR + rb")*"
    return re.compile(rb"\x1b\[7m" + other_style + re.escape(label))


def find_marker_end(output, marker):
    if isinstance(marker, re.Pattern):
        match = marker.search(output)
        return match.end() if match else -1
    start = output.find(marker)
    return start + len(marker) if start >= 0 else -1


def set_size(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def spawn_mitten(command, *, cwd, size, config_home=None, **overrides):
    env = dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=os.fspath(config_home or cwd))
    env.update(overrides)
    child, fd = pty.fork()
    if child == 0:
        os.chdir(cwd)
        set_size(0, *size)
        os.execve(command[0], command, env)
    return child, fd


@contextmanager
def mitten_pty(command, *, cwd, size, **overrides):
    child, fd = spawn_mitten(command, cwd=cwd, size=size, **overrides)
    try:
        yield fd
    except BaseException:
        os.kill(child, signal.SIGKILL)
        raise
    finally:
        _, status = os.waitpid(child, 0)
        os.close(fd)
    assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status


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
        if marker is not None:
            end = find_marker_end(output, marker)
            if end >= 0 and output.find(b"\0", end) >= 0:
                return bytes(output)
    if marker is not None:
        raise AssertionError(f"Missing {marker!r} in {output[-3000:]!r}")
    return bytes(output)


def begin_session(fd, *, confirm=True):
    get_output(fd, 5, re.compile(rb"Tab(?:" + SGR + rb")* scope"))
    os.write(fd, b"\r")
    if confirm:
        get_output(fd, 5, b"Create session")
        os.write(fd, b"\r")


def last_complete_frame(output):
    return output.rsplit(b"\0", 2)[-2]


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
            start = find_marker_end(self.pending, after) if after else 0
            if start != -1:
                end = self.pending.find(delimiter, start)
                if end != -1:
                    end += len(delimiter)
                    output = bytes(self.pending[:end])
                    del self.pending[:end]
                    return output
            data = read_output(self.fd, deadline)
            assert data, f"Missing {delimiter!r} after {after!r} in {self.pending[-3000:]!r}"
            self.pending.extend(data)
