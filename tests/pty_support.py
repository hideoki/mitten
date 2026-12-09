"""Terminal I/O and process helpers for the PTY scenarios."""

from collections import deque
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
import sys
import tempfile
import termios
import threading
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


# Named keys shared by the scenarios and tools/tui_check.py.
KEYS = {
    "enter": b"\r", "tab": b"\t", "shift-tab": b"\x1b[Z", "esc": b"\x1b",
    "space": b" ", "backspace": b"\x7f", "delete": b"\x1b[3~",
    "up": b"\x1b[A", "down": b"\x1b[B", "right": b"\x1b[C", "left": b"\x1b[D",
    "home": b"\x1b[H", "end": b"\x1b[F", "page-up": b"\x1b[5~", "page-down": b"\x1b[6~",
}
# Raw PTY logs of failed runs stay in this directory. CTest sets it per test; the default is the temporary directory.
LOG_DIRECTORY_VARIABLE = "MITTEN_PTY_LOG_DIR"


def key_bytes(name):
    """Encode a named key, a single character, or a C-a / M-x style chord."""
    if name in KEYS:
        return KEYS[name]
    if len(name) == 1:
        return name.encode()
    if len(name) == 3 and name.startswith("C-") and "a" <= name[2] <= "z":
        return bytes([ord(name[2]) - ord("a") + 1])
    if name.startswith("M-") and len(name) > 2:
        return b"\x1b" + key_bytes(name[2:])
    raise ValueError(f"unknown key {name!r}")


_KEY_NAMES = {value: name for name, value in KEYS.items() if name != "space"}
_INPUT_TOKEN = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]|\x1bO.|\x1b[ -~]|[\x00-\x1f\x7f]|[^\x00-\x1f\x7f]+", re.DOTALL)


def describe_input(data):
    """Render input bytes as key names and quoted text for diagnostics, for example "'Start A' enter"."""
    words = []
    for token in _INPUT_TOKEN.findall(data):
        if token in _KEY_NAMES:
            words.append(_KEY_NAMES[token])
        elif len(token) == 2 and token[0] == 0x1b and token[1] not in b"[O":
            words.append("M-" + chr(token[1]))
        elif len(token) == 1 and token[0] < 0x20:
            words.append("C-" + chr(token[0] + 0x60))
        elif token[0] == 0x1b:
            words.append(repr(token))
        else:
            words.append(repr(token.decode(errors="backslashreplace")))
    return " ".join(words)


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
        # The forked child must never return into the test's Python stack, even when exec fails.
        try:
            os.chdir(cwd)
            set_size(0, *size)
            os.execve(command[0], command, env)
        except BaseException as error:
            os.write(2, f"Could not start {command[0]}: {error}\r\n".encode())
        finally:
            os._exit(127)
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


class WaitFailed(AssertionError):
    """A bounded wait on a PtyTerminal timed out or the child exited first. The message holds the diagnostics."""


class PtyTerminal:
    """Own a child process on a PTY: continuous output draining, bounded input, waits, diagnostics, and cleanup.

    A reader thread drains the PTY for the whole lifetime of the child, so the child never blocks on output while a
    test waits for a fixture side effect. Every byte goes to a raw log, to `output` for byte-level assertions, and,
    with `screen=True`, to a pyte screen for waits on the visible terminal (see pty_screen.py).

    Raw and screen waits share one position. A raw wait consumes `output` through the end of the matching frame.
    A screen wait discards the bytes decoded into the returned snapshot, so a later raw wait cannot match stale
    output from before it.
    """

    def __init__(self, command, *, cwd, size, name="mitten", screen=False, raw=True, raw_log=None, timeout=6,
                 context=None, startup=None, **spawn_options):
        self.timeout = timeout
        self.changed = threading.Condition()
        self.output = bytearray()
        self.raw = raw
        self.actions = deque(maxlen=12)
        self.context = context  # Optional callable that returns recent fixture events for diagnostics.
        self.done = False
        self.reader_error = None
        self.status = None
        self.screen = self.stream = None
        if screen:
            from pty_screen import Screen, TerminalStream
            self.screen = Screen(*size)
            self.stream = TerminalStream(self.screen)
        self.owns_log = raw_log is None
        if self.owns_log:
            directory = Path(os.environ.get(LOG_DIRECTORY_VARIABLE) or tempfile.gettempdir())
            directory.mkdir(parents=True, exist_ok=True)
            raw_log = tempfile.NamedTemporaryFile(prefix=f"{name}-", suffix=".pty.log", dir=directory, delete=False,
                                                  buffering=0)
        self.log = raw_log
        self.log_reported = False
        self.closing = threading.Event()
        try:
            self.pid, self.fd = spawn_mitten(command, cwd=cwd, size=size, **spawn_options)
        except BaseException:
            self._close_log(failed=True)
            raise
        self.reader = threading.Thread(target=self._drain, daemon=True)
        try:
            os.set_blocking(self.fd, False)
            self.reader.start()
        except BaseException:
            self.kill()
            os.close(self.fd)
            self._close_log(failed=True)
            raise
        # The caller receives the terminal only after construction, so its own cleanup cannot run if startup fails.
        if startup is not None:
            try:
                startup(self)
            except BaseException:
                self.cleanup()
                raise

    @property
    def log_path(self):
        return self.log.name

    def _drain(self):
        try:
            while not self.closing.is_set():
                if not select.select([self.fd], [], [], 0.1)[0]:
                    continue
                try:
                    data = os.read(self.fd, 65536)
                except BlockingIOError:
                    continue
                if not data:
                    break
                self._receive(data)
        except OSError as error:
            if error.errno != errno.EIO:  # PTY master EOF on Linux.
                self.reader_error = error
        except Exception as error:
            self.reader_error = error
        finally:
            with self.changed:
                self.done = True
                self.changed.notify_all()

    def _receive(self, data):
        """Log, buffer, and decode one read, then wake the waiters, which see only the state after the whole read."""
        self.log.write(data)
        with self.changed:
            if self.raw:
                self.output.extend(data)
            if self.stream is not None:
                self.stream.feed(data)
            self.changed.notify_all()

    def send(self, data, *, label=None, timeout=None):
        """Write all of data within the timeout and record it for diagnostics."""
        self.actions.append(label or describe_input(data))
        timeout = self.timeout if timeout is None else timeout
        deadline = time.monotonic() + timeout
        remaining = memoryview(data)
        while remaining:
            if not select.select([], [self.fd], [], max(0, deadline - time.monotonic()))[1]:
                raise WaitFailed(self.diagnostics("timed out waiting for PTY input to drain", timeout))
            try:
                remaining = remaining[os.write(self.fd, remaining):]
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise WaitFailed(self.diagnostics("timed out waiting for PTY input to drain", timeout)) from None

    def key(self, *names, timeout=None):
        self.send(b"".join(map(key_bytes, names)), label="key " + " ".join(names), timeout=timeout)

    def wait_for(self, check, description, *, timeout=None):
        """Return the first non-None result of check, evaluated under the output lock after each read."""
        timeout = self.timeout if timeout is None else timeout
        deadline = time.monotonic() + timeout
        with self.changed:
            while True:
                if (result := check()) is not None:
                    return result
                if self.done:
                    raise WaitFailed(self.diagnostics(f"Mitten exited while waiting for {description}", timeout))
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise WaitFailed(self.diagnostics(f"timed out waiting for {description}", timeout))
                self.changed.wait(remaining)

    def wait_screen(self, predicate, description, *, after=None, timeout=None):
        """Return a coherent snapshot of the current screen for which predicate(snapshot) holds.

        The predicate runs on the screen as it stands after each read, outside a synchronized update. A frame that
        a later frame in the same read replaces, or that a partial update hides until the next read, is not
        observed: wait for states that persist until the test acts, and hold fixture states that would be
        transient. With `after`, a snapshot or a frame count, only a later complete redraw qualifies. The predicate
        must still check the content that the action produces.
        """
        if self.screen is None:
            raise TypeError("screen waits need PtyTerminal(screen=True), which requires pyte")
        minimum = getattr(after, "frame", after)

        def check():
            if self.screen.synchronized or (minimum is not None and self.screen.frames <= minimum):
                return None
            snapshot = self.screen.snapshot()
            if not predicate(snapshot):
                return None
            self.output.clear()
            return snapshot

        return self.wait_for(check, description, timeout=timeout)

    def wait_text(self, text, *, after=None, timeout=None):
        return self.wait_screen(lambda screen: screen.contains(text), repr(text), after=after, timeout=timeout)

    def wait_bytes(self, marker, description=None, *, timeout=None):
        """Consume and return the raw output through the frame delimiter that follows marker.

        marker is bytes or a compiled bytes pattern. FTXUI ends each frame with a NUL byte.
        """
        def check():
            matched_end = find_marker_end(self.output, marker)
            end = self.output.find(b"\0", matched_end) if matched_end >= 0 else -1
            if end < 0:
                return None
            frame = bytes(self.output[:end + 1])
            del self.output[:end + 1]
            return frame

        return self.wait_for(check, description or repr(marker), timeout=timeout)

    def resize(self, rows, columns):
        """Resize the PTY and, with a screen, wait for a complete redraw at the new size."""
        with self.changed:
            if self.screen is None:
                set_size(self.fd, rows, columns)
                return None
            if (self.screen.lines, self.screen.columns) == (rows, columns):
                return self.screen.snapshot()
            frames = self.screen.frames
            self.screen.resize(lines=rows, columns=columns)
            set_size(self.fd, rows, columns)
        return self.wait_screen(lambda screen: True, f"a redraw at {rows}x{columns}", after=frames)

    def poll(self):
        """Return the exit code once the child has exited, or None. Signals are negative, as in subprocess."""
        if self.status is None:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.status = os.waitstatus_to_exitcode(status)
        return self.status

    def wait_exit(self, timeout=5):
        deadline = time.monotonic() + timeout
        while self.poll() is None:
            if time.monotonic() >= deadline:
                raise WaitFailed(self.diagnostics("timed out waiting for Mitten to exit", timeout))
            time.sleep(0.01)
        return self.status

    def kill(self):
        if self.poll() is None:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            self.status = os.waitstatus_to_exitcode(os.waitpid(self.pid, 0)[1])
        return self.status

    def diagnostics(self, headline, timeout=None):
        """Describe the terminal for a failure: the condition, input, process, fixture events, screen, and log."""
        # The reader decodes under this lock, so the reported screen and counters come from one consistent state.
        with self.changed:
            return self._diagnostics(headline, self.timeout if timeout is None else timeout)

    def _diagnostics(self, headline, timeout):
        lines = [f"{headline} (timeout {timeout:g} s)"]
        if self.actions:
            lines.append("Recent input: " + "; ".join(self.actions))
        try:
            status = self.poll()
        except ChildProcessError:
            status = self.status
        lines.append(f"Process {self.pid}: " + ("running" if status is None else f"exit status {status}"))
        if self.reader_error is not None:
            lines.append(f"PTY reader error: {self.reader_error!r}")
        if self.context is not None:
            try:
                context = self.context()
            except Exception as error:
                context = f"unavailable: {error!r}"
            if context:
                lines += ["Recent fixture events:", context]
        if self.screen is not None:
            snapshot = self.screen.snapshot()
            state = ", inside a synchronized update" if self.screen.synchronized else ""
            lines += [f"Last visible screen ({self.screen.lines}x{self.screen.columns}, {snapshot.frame} complete "
                      f"redraws, {snapshot.update} updates{state}):", snapshot.numbered()]
        elif self.raw:
            lines += ["Unconsumed PTY output (last 1500 bytes):", repr(bytes(self.output[-1500:]))]
        lines.append(f"Raw PTY log: {self.log_path}")
        self.log_reported = True
        return "\n".join(lines)

    def _close_log(self, *, failed):
        if not self.owns_log:
            return
        self.log.close()
        if not failed:
            os.unlink(self.log.name)
        elif not self.log_reported:
            print(f"Raw PTY log: {self.log.name}", file=sys.stderr)

    def cleanup(self):
        """Kill a remaining child, stop the reader, and close the PTY.

        Call it from a finally clause. An owned raw log is removed after success and kept when an exception is
        propagating, so it outlives the scenario's temporary directory.
        """
        failed = sys.exc_info()[0] is not None
        try:
            self.kill()
        finally:
            self.closing.set()
            self.reader.join()
            os.close(self.fd)
            self._close_log(failed=failed or self.reader_error is not None)
