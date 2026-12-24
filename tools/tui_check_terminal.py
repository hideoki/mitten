"""Mitten launch and shutdown for the developer TUI check tool.

PTY lifecycle, output draining, bounded input, screen decoding, and waits come from tests/pty_support.py and
tests/pty_screen.py, which the automated PTY tests share.
"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from pty_screen import Screen, TerminalStream  # noqa: F401  Imported first so a missing pyte is reported.
from pty_support import PtyTerminal


class Session(PtyTerminal):
    def __init__(self, args, root, raw):
        if args.scenario == "activity":
            config = root / "mitten"
            config.mkdir()
            (config / "config.yml").write_text("transcript-detail-level: expanded\n", encoding="utf-8")
        fixture = Path(__file__).resolve().with_name("tui_check_agent.py")
        command = [str(args.mitten), "--acp-version", str(args.acp_version), "--",
                   sys.executable, str(fixture), str(args.acp_version), args.scenario]
        # The tool keeps no unconsumed raw buffer: it only waits on the screen, and a session can run for long.
        super().__init__(
            command, cwd=root, size=(args.rows, args.columns), screen=True, raw=False, raw_log=raw,
            timeout=args.timeout, HOME=str(root), XDG_STATE_HOME=str(root / "state"),
            XDG_DATA_HOME=str(root / "data"), XDG_CACHE_HOME=str(root / "cache"), NO_COLOR="",
        )

    def stop(self):
        def confirm_quit():
            return not self.screen.synchronized and "y quit" in self.screen.snapshot().lines[-1]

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
                            self.changed.wait_for(lambda: self.done or self.screen.ready(), 1)
                        if not self.done:
                            request_quit()
                            if not self.done and confirm_quit():
                                self.send(b"y", timeout=0.5)
                self.changed.wait_for(lambda: self.done, 2)
            return self.wait_exit(1)
        except (OSError, AssertionError):
            # The fixture does not spawn any children and exits when its ACP stdin closes.
            return self.kill()

    def close(self):
        try:
            return self.stop()
        finally:
            self.cleanup()
