"""Decoder and wait-semantics checks for the shared PTY screen layer.

A scripted child writes exactly the bytes each test sends it, so the tests control partial frames and redraws.
"""

import os
from pathlib import Path
import re
import sys
import tempfile
import threading
import unittest
from unittest import mock
import warnings

sys.dont_write_bytecode = True
from pty_screen import Screen, TerminalStream
from pty_support import LOG_DIRECTORY_VARIABLE, PtyTerminal, WaitFailed

BEGIN = b"\x1b[?2026h"
END = b"\x1b[?2026l"


def frame(*rows, reverse=None):
    """Encode a complete FTXUI-style redraw: hide the cursor, repaint every row, and end with NUL."""
    body = b"".join(f"\x1b[{index};1H\x1b[K".encode() + row.encode() for index, row in enumerate(rows, 1))
    if reverse is not None:
        body += f"\x1b[{reverse[0]};{reverse[1]}H\x1b[7m{reverse[2]}\x1b[27m".encode()
    return BEGIN + b"\x1b[?25l" + body + END + b"\0"


def spinner_update(row, glyph):
    """Encode an incremental update: synchronized, but without the cursor hide of a complete redraw."""
    return BEGIN + b"\x1b7" + f"\x1b[{row};1H{glyph}".encode() + b"\x1b8" + END


# Both views draw a prompt separator four rows from the bottom and show Disconnected, as in issue #109.
SWITCHER = ("Switch session · all directories", "○ First workspace   Disconnected", "first ──────────",
            "› Type a prompt", "fixture", "Tab scope")
CONVERSATION = ("! Agent disconnected", "", "first ══════════", "› Type a prompt", "fixture", "Disconnected")


def child():
    """Write each hex-encoded line from stdin verbatim, and exit on an empty line."""
    import tty
    tty.setraw(0)
    os.write(1, b"child ready")
    pending = b""
    while data := os.read(0, 4096):
        pending += data
        while b"\n" in pending:
            line, pending = pending.split(b"\n", 1)
            if not line:
                return
            os.write(1, bytes.fromhex(line.decode()))


class DecoderTest(unittest.TestCase):
    def setUp(self):
        self.screen = Screen(6, 40)
        self.stream = TerminalStream(self.screen)

    def feed_bytewise(self, data):
        for byte in data:
            self.stream.feed(bytes([byte]))

    def test_partial_frame_is_incoherent_until_its_end(self):
        data = b"\x1bP$q q\x1b\\" + frame("Café 世界 Choice", "second row", reverse=(2, 1, "second"))
        self.feed_bytewise(data[:-len(END) - 1])
        self.assertTrue(self.screen.synchronized)
        self.assertEqual(self.screen.frames, 0)
        self.feed_bytewise(data[-len(END) - 1:])
        snapshot = self.screen.snapshot()
        self.assertEqual((snapshot.frame, snapshot.update), (1, 1))
        self.assertEqual(snapshot.lines[:2], ("Café 世界 Choice", "second row"))
        self.assertTrue(snapshot.highlighted("second"))
        self.assertFalse(snapshot.highlighted("Choice"))
        self.assertEqual(snapshot.row_of("second"), 1)
        self.assertEqual(snapshot.region(rows=slice(0, 1), columns=slice(10, None)).text(), "Choice")

    def test_incremental_update_is_not_a_complete_redraw(self):
        self.stream.feed(frame("first"))
        before = self.screen.snapshot()
        self.stream.feed(spinner_update(3, "⠋"))
        after = self.screen.snapshot()
        self.assertEqual((after.frame, after.update), (before.frame, before.update + 1))
        self.assertEqual(after.lines[2], "⠋")
        self.assertEqual(before.lines[2], "", "a snapshot must not change after later output")


class WaitTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="mitten-pty-screen-")
        self.addCleanup(self.directory.cleanup)
        patch = mock.patch.dict(os.environ, {LOG_DIRECTORY_VARIABLE: self.directory.name})
        patch.start()
        self.addCleanup(patch.stop)
        self.terminal = self.start()

    def start(self):
        terminal = PtyTerminal([sys.executable, str(Path(__file__).resolve()), "--child"], cwd=self.directory.name,
                               size=(6, 40), name="pty-screen-test", screen=True, timeout=2)
        try:
            terminal.wait_text("child ready")
        except BaseException:
            terminal.cleanup()
            raise
        return terminal

    def tearDown(self):
        try:
            # A test may already have ended the child. Writing to the PTY after the child exits fails with EIO
            # on macOS, while Linux accepts the write.
            if self.terminal.poll() is None:
                self.terminal.send(b"\n")
            self.terminal.wait_exit()
        finally:
            self.terminal.cleanup()

    def emit(self, data):
        self.terminal.send(data.hex().encode() + b"\n", label=f"emit {data[:24]!r}")

    def test_returns_the_matching_snapshot(self):
        self.emit(frame("Alpha"))
        alpha = self.terminal.wait_text("Alpha")
        self.emit(frame("Beta"))
        beta = self.terminal.wait_text("Beta")
        self.assertEqual(alpha.lines[0], "Alpha")
        self.assertGreater(beta.frame, alpha.frame)

    def test_partial_frame_does_not_satisfy_a_wait(self):
        data = frame("Target")
        self.emit(data[:-len(END) - 1])
        with self.assertRaises(WaitFailed) as failure:
            self.terminal.wait_text("Target", timeout=0.3)
        self.assertIn("inside a synchronized update", str(failure.exception))
        self.emit(data[-len(END) - 1:])
        self.assertEqual(self.terminal.wait_text("Target").frame, 1)

    def test_view_predicate_skips_a_repeated_label(self):
        self.emit(frame(*SWITCHER))
        # A plain text wait accepts the switcher, whose status column repeats the label.
        self.assertTrue(self.terminal.wait_text("Disconnected").contains("Switch session"))

        def conversation_status(screen):
            return not screen.contains("Switch session") and screen.lines[-1].startswith("Disconnected")

        with self.assertRaises(WaitFailed):
            self.terminal.wait_screen(conversation_status, "the conversation status", timeout=0.3)
        self.emit(frame(*CONVERSATION))
        screen = self.terminal.wait_screen(conversation_status, "the conversation status")
        self.assertIn("══", screen.region(rows=slice(-4, -3)).text())

    def test_after_requires_a_later_complete_redraw(self):
        self.emit(frame("Count 1"))
        first = self.terminal.wait_text("Count 1")
        self.emit(spinner_update(3, "⠋"))
        updated = self.terminal.wait_screen(lambda screen: screen.update > first.update, "a spinner update")
        self.assertEqual(updated.frame, first.frame)
        with self.assertRaises(WaitFailed):
            self.terminal.wait_text("Count 1", after=first, timeout=0.3)
        self.emit(frame("Count 1"))
        self.assertEqual(self.terminal.wait_text("Count 1", after=first).frame, first.frame + 1)

    def test_waits_see_the_screen_after_each_read(self):
        # Inject reads directly so the coalescing is deterministic rather than up to the PTY.
        self.terminal._receive(frame("Alpha") + frame("Beta"))
        with self.assertRaises(WaitFailed):
            self.terminal.wait_text("Alpha", timeout=0.2)
        self.assertEqual(self.terminal.wait_text("Beta").frame, 2)

        # A trailing partial update hides a completed matching frame until that update ends.
        self.terminal._receive(frame("Gamma") + BEGIN + b"\x1b[3;1Hpartial")
        with self.assertRaises(WaitFailed):
            self.terminal.wait_text("Gamma", timeout=0.2)
        self.terminal._receive(END)
        self.assertTrue(self.terminal.wait_text("Gamma").contains("partial"))

    def test_screen_wait_discards_raw_output_it_decoded(self):
        self.emit(b"Old marker\0")
        self.terminal.wait_text("Old marker")
        with self.assertRaises(WaitFailed):
            self.terminal.wait_bytes(b"Old marker", timeout=0.3)
        self.emit(b"New marker\0")
        self.assertTrue(self.terminal.wait_bytes(b"New marker").endswith(b"New marker\0"))

    def test_failure_diagnostics(self):
        self.terminal.context = lambda: "7: pid 42 session/new"
        self.emit(frame("Visible state", "second row"))
        self.terminal.wait_text("Visible state")
        with self.assertRaises(WaitFailed) as failure:
            self.terminal.wait_text("missing marker", timeout=0.2)
        message = str(failure.exception)
        self.assertTrue(message.startswith("timed out waiting for 'missing marker'"), message)
        for expected in ("Recent input: ", "emit b'\\x1b[?2026h", f"Process {self.terminal.pid}: running",
                         "Recent fixture events:\n7: pid 42 session/new",
                         "Last visible screen (6x40, 1 complete redraws, 1 updates):",
                         "1 | Visible state\n2 | second row", f"Raw PTY log: {self.terminal.log_path}"):
            self.assertIn(expected, message)

    def test_failed_startup_cleans_up_and_keeps_the_log(self):
        self.enterContext(warnings.catch_warnings())
        warnings.simplefilter("ignore", DeprecationWarning)
        threads = threading.active_count()

        def startup(terminal):
            terminal.wait_text("child ready")
            terminal.wait_text("never shown", timeout=0.2)

        with self.assertRaises(WaitFailed) as failure:
            PtyTerminal([sys.executable, str(Path(__file__).resolve()), "--child"], cwd=self.directory.name,
                        size=(6, 40), name="pty-startup-test", screen=True, startup=startup)
        message = str(failure.exception)
        self.assertIn("timed out waiting for 'never shown' (timeout 0.2 s)", message)
        pid = int(re.search(r"^Process (\d+): running$", message, re.MULTILINE)[1])
        with self.assertRaises(ChildProcessError):
            os.waitpid(pid, os.WNOHANG)
        self.assertEqual(threading.active_count(), threads)
        log, = Path(self.directory.name).glob("pty-startup-test-*.pty.log")
        self.assertIn(f"Raw PTY log: {log}", message)
        self.assertIn(b"child ready", log.read_bytes())

    def test_exit_while_waiting(self):
        self.terminal.send(b"\n")
        with self.assertRaises(WaitFailed) as failure:
            self.terminal.wait_text("never", timeout=2)
        self.assertIn("Mitten exited while waiting for 'never'", str(failure.exception))
        self.assertEqual(self.terminal.wait_exit(), 0)

    def test_raw_log_is_kept_only_after_failure(self):
        # Forking beside the running terminal's reader thread is safe here: the child only execs.
        self.enterContext(warnings.catch_warnings())
        warnings.simplefilter("ignore", DeprecationWarning)
        passed = self.start()
        try:
            pass
        finally:
            passed.cleanup()
        self.assertFalse(Path(passed.log_path).exists())

        failed = self.start()
        with self.assertRaises(RuntimeError), mock.patch("sys.stderr"):
            try:
                raise RuntimeError("scenario failure")
            finally:
                failed.cleanup()
        self.assertIn(b"child ready", Path(failed.log_path).read_bytes())


if __name__ == "__main__":
    if sys.argv[1:] == ["--child"]:
        child()
    else:
        unittest.main()
