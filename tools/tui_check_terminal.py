"""PTY lifecycle and terminal decoding for the developer TUI check tool."""

import errno
import os
from pathlib import Path
import select
import signal
import sys
import threading
import time

import pyte

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from pty_support import set_size, spawn_mitten


class Screen(pyte.Screen):
    def __init__(self, rows, columns):
        super().__init__(columns, rows)
        self.normal_buffer = None
        self.synchronized = False
        self.redrawing = False
        self.frames = 0

    def set_mode(self, *modes, private=False):
        if private and 1049 in modes and self.normal_buffer is None:
            self.save_cursor()
            self.normal_buffer = self.buffer.copy()
            self.buffer.clear()
            self.cursor_position()
        if private and 2026 in modes:
            self.synchronized = True
        super().set_mode(*modes, private=private)

    def reset_mode(self, *modes, private=False):
        if private and 1049 in modes and self.normal_buffer is not None:
            self.buffer.clear()
            self.buffer.update(self.normal_buffer)
            self.normal_buffer = None
            self.restore_cursor()
        # FTXUI hides the cursor before a full repaint. Mitten's spinner also
        # uses synchronized updates, but leaves cursor visibility alone.
        if private and 25 in modes and self.synchronized:
            self.redrawing = True
        if private and 2026 in modes and self.synchronized:
            self.synchronized = False
            self.frames += self.redrawing
            self.redrawing = False
        super().reset_mode(*modes, private=private)

    def text(self):
        return "\n".join(line.rstrip(" ") for line in self.display)

    def ready(self):
        # At startup the single-line draft places the header four rows from the bottom.
        if not self.frames or self.synchronized or self.lines < 4:
            return False
        header = self.buffer[self.lines - 4]
        return "──" in self.display[-4] and not any(cell.data == "─" and cell.bold for cell in header.values())

    def highlighted(self, marker):
        for row in range(self.lines):
            line = self.buffer[row]
            if marker in "".join(line[i].data if line[i].reverse else "\0" for i in range(self.columns)):
                return True
        return False


class TerminalStream(pyte.ByteStream):
    """Skip FTXUI's DCS query, which pyte would otherwise render as text."""

    def __init__(self, screen):
        super().__init__(screen)
        self.in_dcs = False
        self.trailing_escape = b""

    def feed(self, data):
        data = self.trailing_escape + data
        self.trailing_escape = b""
        while data:
            text, delimiter, data = data.partition(b"\x1b\\" if self.in_dcs else b"\x1bP")
            if not delimiter and text.endswith(b"\x1b"):
                text, self.trailing_escape = text[:-1], b"\x1b"
            if not self.in_dcs:
                super().feed(text)
            if delimiter:
                self.in_dcs = not self.in_dcs


class Session:
    def __init__(self, args, root, raw):
        self.screen = Screen(args.rows, args.columns)
        self.stream = TerminalStream(self.screen)
        self.changed = threading.Condition()
        self.closing = threading.Event()
        self.done = False
        self.reader_error = None
        self.timeout = args.timeout
        self.raw = raw
        if args.scenario == "activity":
            config = root / "mitten"
            config.mkdir()
            (config / "config.yml").write_text("transcript-detail-level: expanded\n", encoding="utf-8")
        fixture = Path(__file__).resolve().with_name("tui_check_agent.py")
        command = [str(args.mitten), "--acp-version", str(args.acp_version), "--",
                   sys.executable, str(fixture), str(args.acp_version), args.scenario]
        self.pid, self.fd = spawn_mitten(
            command, cwd=root, size=(args.rows, args.columns), HOME=str(root),
            XDG_STATE_HOME=str(root / "state"), XDG_DATA_HOME=str(root / "data"),
            XDG_CACHE_HOME=str(root / "cache"), NO_COLOR="",
        )
        self.reader = threading.Thread(target=self.drain)
        try:
            os.set_blocking(self.fd, False)
            self.reader.start()
        except BaseException:
            self.kill()
            os.close(self.fd)
            raise

    def drain(self):
        try:
            while not self.closing.is_set():
                if not select.select([self.fd], [], [], 0.1)[0]:
                    continue
                data = os.read(self.fd, 65536)
                if not data:
                    break
                self.raw.write(data)
                with self.changed:
                    self.stream.feed(data)
                    self.changed.notify_all()
        except OSError as error:
            if error.errno != errno.EIO:  # PTY master EOF on Linux.
                self.reader_error = error
        except Exception as error:
            self.reader_error = error
        finally:
            with self.changed:
                self.done = True
                self.changed.notify_all()

    def send(self, data, timeout=None):
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        remaining = memoryview(data)
        while remaining:
            if not select.select([], [self.fd], [], max(0, deadline - time.monotonic()))[1]:
                raise TimeoutError("PTY input did not drain")
            try:
                remaining = remaining[os.write(self.fd, remaining):]
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise TimeoutError("PTY input did not drain") from None

    def wait(self, predicate, description):
        with self.changed:
            if not self.changed.wait_for(
                lambda: self.done or (not self.screen.synchronized and predicate()), self.timeout
            ):
                raise TimeoutError(f"timed out waiting for {description}")
            if self.done:
                if self.reader_error is not None:
                    raise RuntimeError(f"PTY reader failed: {self.reader_error}") from self.reader_error
                raise RuntimeError(f"Mitten exited while waiting for {description}")

    def resize(self, rows, columns):
        with self.changed:
            if (self.screen.lines, self.screen.columns) == (rows, columns):
                return
            frames = self.screen.frames
            self.screen.resize(lines=rows, columns=columns)
            set_size(self.fd, rows, columns)
        self.wait(lambda: self.screen.frames > frames, "a redraw after resize")

    def kill(self):
        try:
            os.kill(self.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        return os.waitstatus_to_exitcode(os.waitpid(self.pid, 0)[1])

    def stop(self):
        def confirm_quit():
            return not self.screen.synchronized and "y quit" in self.screen.display[-1]

        def request_quit():
            self.send(b"\x18\x03", timeout=0.5)
            self.changed.wait_for(lambda: self.done or confirm_quit(), 1)

        try:
            with self.changed:
                if not self.done:
                    request_quit()
                    if not self.done and confirm_quit():
                        # Let the fixture finish cancellation while the app is still reading ACP.
                        self.send(b"n", timeout=0.5)
                        self.changed.wait_for(lambda: self.done or not confirm_quit(), 1)
                        if not self.done:
                            self.send(b"\x03\x03", timeout=0.5)
                            self.changed.wait_for(
                                lambda: self.done or (not self.screen.synchronized and self.screen.ready()), 1
                            )
                        if not self.done:
                            request_quit()
                            if not self.done and confirm_quit():
                                self.send(b"y", timeout=0.5)
                self.changed.wait_for(lambda: self.done, 2)
            deadline = time.monotonic() + 1
            while time.monotonic() < deadline:
                pid, status = os.waitpid(self.pid, os.WNOHANG)
                if pid:
                    return os.waitstatus_to_exitcode(status)
                time.sleep(0.01)
        except OSError:
            pass
        # The fixture does not spawn any children and exits when its ACP stdin closes.
        return self.kill()

    def close(self):
        try:
            return self.stop()
        finally:
            self.closing.set()
            self.reader.join()
            os.close(self.fd)
