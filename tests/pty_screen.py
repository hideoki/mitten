"""Visible-screen decoding for PTY tests and the interactive TUI check tool.

This module requires pyte, a test and developer dependency (see tests/requirements.txt). PtyTerminal in
pty_support.py imports it only when a caller asks for screen decoding, so raw-byte scenarios do not need pyte.
"""

from dataclasses import dataclass
from functools import cached_property

import pyte
from wcwidth import wcwidth


def _render(row):
    """Yield the visible characters of one row, skipping the stub cell after a wide character as pyte does."""
    wide = False
    for cell in row:
        if wide:
            wide = False
            continue
        wide = bool(cell.data) and wcwidth(cell.data[0]) == 2
        yield cell


@dataclass(frozen=True, eq=False)
class Snapshot:
    """An immutable copy of a coherent visible screen.

    `frame` counts the complete redraws decoded before this copy and `update` counts every completed synchronized
    update, including incremental animation updates such as the spinner. Neither count proves that an action took
    effect: assert the visible content that the action produces.
    """

    cells: tuple[tuple[pyte.screens.Char, ...], ...]
    cursor: tuple[int, int, bool]  # Zero-based row and column, and whether the cursor is hidden.
    frame: int
    update: int

    @cached_property
    def lines(self):
        return tuple("".join(cell.data for cell in _render(row)).rstrip(" ") for row in self.cells)

    def text(self):
        return "\n".join(self.lines)

    def contains(self, text):
        """Return whether text appears on one row."""
        return any(text in line for line in self.lines)

    def highlighted(self, text):
        """Return whether text appears in consecutive reverse-video cells on one row."""
        return any(text in "".join(cell.data if cell.reverse else "\0" for cell in _render(row)) for row in self.cells)

    def row_of(self, text):
        """Return the zero-based index of the first row that contains text, or None."""
        return next((index for index, line in enumerate(self.lines) if text in line), None)

    def region(self, rows=slice(None), columns=slice(None)):
        """Return the rows and columns selected by Python slices as a snapshot with the same counters."""
        return Snapshot(tuple(row[columns] for row in self.cells[rows]), self.cursor, self.frame, self.update)

    def ready(self):
        """Return whether Mitten shows the idle prompt header after a complete redraw.

        With a single-line draft the header is four rows from the bottom. A running turn draws bold cells in it.
        """
        if not self.frame or len(self.cells) < 4:
            return False
        return "──" in self.lines[-4] and not any(cell.data == "─" and cell.bold for cell in self.cells[-4])

    def numbered(self):
        width = len(str(len(self.lines)))
        return "\n".join(f"{index:>{width}} | {line}" for index, line in enumerate(self.lines, 1))


class Screen(pyte.Screen):
    """A pyte screen that tracks the alternate screen and synchronized updates.

    FTXUI wraps a complete redraw in a synchronized update (mode 2026) and hides the cursor before it. Mitten's
    spinner also uses synchronized updates but leaves cursor visibility alone. `frames` counts the former and
    `updates` counts both.
    """

    def __init__(self, rows, columns):
        super().__init__(columns, rows)
        self.normal_buffer = None
        self.synchronized = False
        self.redrawing = False
        self.frames = 0
        self.updates = 0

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
        if private and 25 in modes and self.synchronized:
            self.redrawing = True
        if private and 2026 in modes and self.synchronized:
            self.synchronized = False
            self.frames += self.redrawing
            self.updates += 1
            self.redrawing = False
        super().reset_mode(*modes, private=private)

    def snapshot(self):
        rows = tuple(tuple(self.buffer[y][x] for x in range(self.columns)) for y in range(self.lines))
        return Snapshot(rows, (self.cursor.y, self.cursor.x, self.cursor.hidden), self.frames, self.updates)

    def text(self):
        return self.snapshot().text()

    def ready(self):
        return not self.synchronized and self.snapshot().ready()

    def highlighted(self, text):
        return self.snapshot().highlighted(text)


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
