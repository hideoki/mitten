import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from acp_fixture import Fixture, eventually
from multi_session_fixture import FIRST, LONG_CATALOG_ID, SAVED, SECOND
from pty_support import (ANSI_CSI, LEAVE_SCREEN, READY, RUNNING, SGR, SHOW_CURSOR, SYNC_END, PtyTerminal,
                         highlighted_text, last_complete_frame, set_size)


FIXTURE_PATH = str(Path(__file__).resolve().with_name("multi_session_fixture.py"))
QUIT_WARNING = b"Quit Mitten and interrupt unfinished work in"


def records(root):
    return Fixture(root).all()


def watch(root, method, predicate=None):
    return Fixture(root).wait(method=method, where=predicate)


class Terminal(PtyTerminal):
    def __init__(self, executable, root, *, preset=False, resume=False, version=1, mode="shared", log=False, home=None,
                 size=(27, 108), create=True, screen=False):
        self.root = root
        self.fixture = Fixture(root)
        config = root / "mitten"
        config.mkdir(exist_ok=True)
        env = dict(MITTEN_TEST_ROOT=str(root), MITTEN_TEST_VERSION=str(version), MITTEN_TEST_MODE=mode)
        if home is not None:
            env["HOME"] = str(home)
        argv = [executable, "--acp-version", str(version)]
        if resume:
            argv += ["--resume", "A"]
        if log:
            argv += ["--protocol-log", str(root / "protocol.log")]
        argv += ["fixture"] if preset else ["--", sys.executable, FIXTURE_PATH, "--agent"]
        super().__init__(argv, cwd=root / FIRST, size=size, name=root.name, screen=screen, config_home=root,
                         context=lambda: self.fixture.summary(limit=15),
                         startup=Terminal.create_session if create and not resume else None, **env)

    def create_session(self):
        self.wait("Tab scope", strip_sgr=True)
        self.send(b"\r")

    def wait(self, marker, *, strip_sgr=False):
        if strip_sgr:
            gap = rb"(?:" + SGR + rb")*"
            needle = re.compile(gap.join(re.escape(character.encode()) for character in marker))
        else:
            needle = marker.encode() if isinstance(marker, str) else marker
        return self.wait_bytes(needle, repr(marker))

    def check_spinner_updates(self, *cells):
        glyphs = "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏"
        glyph = b"(" + b"|".join(char.encode() for char in glyphs) + b")"
        colors = b"" if os.environ.get("NO_COLOR") else b"\x1b[96m\x1b[49m"
        update = b""
        for index, (row, column, highlighted) in enumerate(cells):
            inverse = b"\x1b[7m" if highlighted else b""
            update += re.escape(f"\x1b[{row};{column}H".encode() + inverse + colors)
            update += (glyph if index == 0 else rb"\1") + rb"(?:" + SGR + rb")*"
        pattern = re.compile(update + re.escape(b"\x1b8" + SYNC_END))
        seen = set()

        def two_glyphs():
            while match := pattern.search(self.output):
                seen.add(match[1])
                del self.output[:match.end()]
            return True if len(seen) >= 2 else None

        self.wait_for(two_glyphs, f"two spinner glyphs at {cells}", timeout=4)

    def cmd(self, command):
        self.send(b"\x1bx" + command.encode() + b"\r", label=f"command {command!r}")

    def wait_created(self, directory):
        """Wait until the session opened in directory accepts prompts, and return its screen or raw frame.

        Mitten selects a new buffer when setup starts, so its directory and empty draft show before the session is
        ready, and the command input that opened it still shows the previous buffer's idle header. The prompt header
        draws a dashed rule until setup completes, including while preset settings are applied, so only an idle
        header that names the directory identifies the new session after setup.
        """
        description = f"the idle header of the session in {directory}"
        if self.screen is not None:
            return self.wait_screen(lambda screen: conversation_ready(screen) and directory in screen.lines[-4],
                                    description)
        header = re.compile(rb"\r\n(?![^\r\n]*" + re.escape(RUNNING) + rb")[^\r\n]*" +
                            re.escape(directory.encode()) + rb"[^\r\n]*\x1b\[2m" + "─".encode())

        def created():
            # Consume whole frames: a later frame of the switcher or another buffer must not complete a match.
            while (end := self.output.find(b"\0")) >= 0:
                frame = bytes(self.output[:end + 1])
                del self.output[:end + 1]
                if header.search(frame) and b"Switch session" not in re.sub(SGR, b"", frame):
                    return frame
            return None

        return self.wait_for(created, description)

    def switch(self, key):
        self.send(b"\x03b", label="open the session switcher")
        self.wait("Open sessions")
        self.send(key + b"\r")

    def close(self, *, confirm_running=False):
        self.send(b"\x18\x03", label="quit")
        if confirm_running:
            self.wait(QUIT_WARNING)
            self.send(b"y")
        self.wait(LEAVE_SCREEN)
        self.check_exit()

    def check_exit(self):
        assert self.wait_exit() == 0, self.status


def conversation(screen):
    """Return whether the snapshot shows a conversation view rather than the session switcher."""
    return not screen.contains("Switch session")


def conversation_ready(screen):
    """Return whether a conversation view shows the idle prompt header. The switcher draws a similar separator."""
    return conversation(screen) and screen.ready()


def setup(root):
    for folder in (FIRST, SECOND, SAVED, "mitten"):
        (root / folder).mkdir()
    (root / SECOND / "data with spaces.txt").write_text("Attachment data", encoding="utf-8")
    editor = json.dumps([sys.executable, FIXTURE_PATH, "--edit"])
    (root / "mitten" / "config.yml").write_text(f"editor: {editor}\n", encoding="utf-8")


def forced_restart(executable):
    with TemporaryDirectory(prefix="mitten-force-restart-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.send(b"Hold A\r")
            tty.wait("Job A started")
            original = watch(root, "session/prompt", lambda event: event["params"]["sessionId"] == "A")
            tty.cmd("new-session ../second folder")
            tty.wait_created("second folder")
            tty.cmd("attach data with spaces.txt")
            tty.wait("Queued data with spaces.txt")
            tty.send(b"B draft kept")
            tty.wait("B draft kept")
            tty.switch(b"\x1b[A")
            tty.wait("Job A started")
            tty.send(b"A draft kept")
            tty.wait("A draft kept")
            (root / "request-a").touch()
            tty.wait("Approve job A")

            tty.cmd("restart-agent force")
            review = tty.wait("Force restart the agent and reopen this session?")
            assert b"First workspace" in review and b"Second workspace" in review, review
            tty.send(b"n")
            tty.wait("Approve job A")
            assert not any(event["method"] == "initialize" and event["pid"] != original["pid"]
                           for event in records(root) if "method" in event)

            tty.cmd("restart-agent force")
            tty.wait("Force restart the agent and reopen this session?")
            tty.send(b"y")
            tty.wait("Replayed A")
            reopened = watch(root, "session/load", lambda event: event["params"]["sessionId"] == "A")
            assert reopened["pid"] != original["pid"]
            tty.send(b"!")
            tty.wait("A draft kept!")
            tty.switch(b"\x1b[B")
            tty.wait("B draft kept")
            tty.cmd("reopen-session")
            tty.wait("Replayed B")
            tty.send(b"\r")
            sent = watch(root, "session/prompt", lambda event: event["params"]["sessionId"] == "B")
            assert sent["params"]["prompt"][0]["text"] == "B draft kept", sent
            assert sent["params"]["prompt"][1]["uri"] == (root / SECOND / "data with spaces.txt").as_uri(), sent
            (root / "complete-b").touch()
            tty.wait("Job B completed")
            tty.close()
        finally:
            tty.cleanup()


def launchers(executable):
    with TemporaryDirectory(prefix="mitten-launchers-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        helper = [sys.executable, FIXTURE_PATH, "--launch"]
        args = ["dir={{_cwd}}", "two words; $HOME"]
        commands = {
            "background": {"command": helper + ["background"] + args},
            "here": {"command": helper + ["here"] + args, "terminal": True},
            "invalid": {"command": helper + ["invalid", "{{field}}"]},
            "unavailable": {"command": helper + ["invalid", "{{_preset_name}}"]},
            "missing": {"command": [str(root / "absent")]},
        }
        (root / "mitten" / "config.yml").write_text(json.dumps({"launchers": commands}))
        tty = Terminal(executable, root, screen=True)
        try:
            tty.wait_created(FIRST)
            tty.cmd("new-session ../second folder")
            tty.wait_created(SECOND)
            tty.send(b"kept draft")
            tty.cmd("launcher")
            tty.wait_text("background")
            tty.send(b"ba\t")
            tty.wait_text("M-x launcher background")
            tty.send(b"\r")
            eventually((root / "background").exists)
            tty.cmd("launcher here")
            eventually((root / "here").exists)
            tty.wait_text("kept draft")
            for name, error in (("invalid", "Unresolved placeholder field"),
                                ("unavailable", "_preset_name is unavailable"),
                                ("missing", "External opener: Start")):
                tty.cmd("launcher " + name)
                assert tty.wait_text(error).contains("kept draft")
            (root / "release-background").touch()
            assert tty.wait_text("External opener failed (exit 7)").contains("kept draft")
            assert not (root / "invalid").exists()
            assert not any(event.get("method") == "session/prompt" for event in records(root))
            tty.close()
        finally:
            tty.cleanup()


def directory_selection(executable):
    with TemporaryDirectory(prefix="mitten-directories-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "second draft").mkdir()

        def git(*args):
            subprocess.run(["git", *args], cwd=root / FIRST, check=True)

        git("init", "-q", "-b", "main")
        git("-c", "user.name=Fixture", "-c", "user.email=fixture@example.org", "commit", "-q", "--allow-empty",
            "--no-gpg-sign", "-m", "Fixture")
        git("worktree", "add", "-q", "--detach", str(root / SAVED))
        tty = Terminal(executable, root, home=root, screen=True, size=(24, 80))
        try:
            tty.wait(READY)
            tty.send(b"\x1bxnew-session ")
            tty.wait_text("worktree main")
            screen = tty.wait_text("detached HEAD")
            main = screen.row_of("worktree main")
            detached = screen.row_of("detached HEAD")
            assert screen.cells[main][0].reverse and not screen.cells[detached][0].reverse, screen.numbered()
            main_cells = screen.cells[main]
            branch = main_cells[screen.lines[main].index("main")]
            path = main_cells[screen.lines[main].index(f"/{FIRST}")]
            assert not branch.reverse and not path.reverse, screen.numbered()
            expected_colors = ("default", "default") if os.environ.get("NO_COLOR") else ("brightgreen", "brightbrown")
            assert (branch.fg, path.fg) == expected_colors, (branch, path, screen.numbered())
            status = screen.cells[detached][screen.lines[detached].index("detached HEAD")]
            assert status.fg == "default", (status, screen.numbered())
            tty.send(b"~/sec")
            tty.wait_text("~/second draft/")
            tty.wait_text("~/second folder/")
            tty.send(b"\x0e\t")
            tty.wait_text("M-x new-session ~/second folder/")
            tty.send(b"\r")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.wait_text("/second folder")
            tty.send(b"\x1bxnew-session ../first/")
            tty.wait_text("worktree main")
            tty.wait_text("detached HEAD")
            tty.send(b"\x0e\t")
            tty.wait_screen(lambda screen: any(SAVED in line and "M-x" in line for line in screen.lines),
                            "linked worktree in the command input")
            tty.send(b"\r")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SAVED))
            tty.wait_text(f"/{SAVED}")

            # The options form edits the primary directory with the same candidates before it creates a session.
            before = tty.fixture.mark()
            tty.send(b"\x1bxnew-session-with-options ../first\r")
            form = tty.wait_text("Session options for new session")
            assert form.contains(f"~/{FIRST}") and form.contains("Working directory"), form.text()
            tty.send(b"\r\x15")
            tty.wait_text("worktree main")
            tty.wait_text("detached HEAD")
            tty.send(b"~/sec")
            tty.wait_text("~/second draft/")
            tty.send(b"\x0e\t")
            tty.wait_screen(lambda screen: screen.contains("~/second folder/") and not screen.contains("~/second draft/"),
                            "the filled working directory")
            tty.send(b"\r")
            tty.wait_screen(lambda screen: screen.highlighted("~/second folder/"), "the stored working directory")
            tty.fixture.expect_none(before, method="session/new")
            tty.send(b"\x0e\x0e\x0e\r")
            created = tty.fixture.wait(before, method="session/new")
            assert created["params"]["cwd"] == str(root / SECOND), created
            tty.close()
        finally:
            tty.cleanup()


def shared_tui(executable):
    with TemporaryDirectory(prefix="mitten-buffers-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.send(b"Start A\r")
            tty.wait("Job A started")
            tty.cmd("new-session ../second folder")
            tty.wait_created("second folder")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.send(b"@")
            tty.wait("data with spaces.txt")
            tty.send(b"data\t\r")
            tty.wait('@"data with spaces.txt"')
            tty.send(b" B draft with spaces")
            tty.wait("B draft with spaces")

            (root / "request-a").touch()
            tty.send(b"\x03b")
            tty.wait("Action required")
            tty.send(b"\x1b[A\r\x1b[B\r")
            frame = last_complete_frame(tty.wait("Approve job A"))
            assert b"\x1b[7m  Allow once" not in frame, frame
            assert not any(e.get("id") == "question-a" for e in records(root))
            tty.send(b"\x1b[B")
            tty.wait("\x1b[7m  Allow once")
            (root / "replace-question").touch()
            tty.wait("Replacement for A")
            tty.send(b"\r")
            time.sleep(0.1)
            assert not any(e.get("id") == "replacement-a" for e in records(root))
            tty.send(b"\t")
            tty.wait("\x1b[7m  Allow once")
            tty.send(b"\x1b[13u")
            try:
                eventually(lambda: any(e.get("id") == "replacement-a" and
                                       e.get("result", {}).get("outcome", {}).get("optionId") == "allow-a"
                                       for e in records(root)))
            except AssertionError:
                raise AssertionError(records(root))

            tty.switch(b"\x1b[B")
            tty.wait("B draft with spaces")
            tty.send(b"\x18\x05")
            tty.wait("Edited B draft")
            watch(root, "mock/finished", lambda e: e["session"] == "A")
            tty.send(b"\r")
            sent = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "B")
            assert sent["params"]["prompt"] == [{"type": "text", "text": "Edited B draft"}], sent
            (root / "complete-b").touch()
            tty.wait("Job B completed")

            tty.send(b"\x03b")
            tty.wait("Switch session · all directories")
            scope = {}
            first_catalog = watch(root, "session/list", lambda e: e["id"] > sent["id"] and e["params"] == scope)
            tty.send(b"\x07")
            tty.send(b"\x03b")
            watch(root, "session/list", lambda e: e["id"] > first_catalog["id"] and e["params"] == scope)
            assert "Switch session · all directories".encode() in tty.wait("Saved workspace")
            load = tty.fixture.hold("load-c", "session/load", session="C")
            tty.send(b"\x13Saved workspace\r")
            load.received()
            tty.switch(b"\x1b[A")
            tty.wait("Job A completed")
            tty.send(b"Draft kept during load")
            tty.wait("Draft kept during load")
            load.release()
            load.replied()
            tty.send(b"!")
            tty.wait("Draft kept during load!")
            tty.send(b"\x15")
            tty.switch(b"\x1b[B")
            tty.wait("Job B completed")
            tty.send(b"Discard me")
            tty.wait("Discard me")
            tty.send(b"\x03k")
            tty.wait("Discard unsent draft")
            tty.send(b"n")
            tty.wait("Discard me")
            tty.send(b"\x03ky")
            tty.wait("Job A completed")
            tty.close()
            closes = [e["params"]["sessionId"] for e in records(root) if e.get("method") == "session/close"]
            assert closes == ["B"], closes
        finally:
            tty.cleanup()


def attachment_queue(executable):
    with TemporaryDirectory(prefix="mitten-attachment-queue-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        for name in ("keep.txt", "remove me.txt"):
            (root / FIRST / name).touch()
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.cmd("attach keep.txt")
            tty.wait("Queued keep.txt")
            tty.cmd("attach remove me.txt")
            tty.wait("Queued remove me.txt")
            tty.send(b"A unsent draft")
            tty.wait("A unsent draft")
            tty.cmd("new-session ../second folder")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.wait_created("second folder")
            tty.cmd("attach data with spaces.txt")
            tty.wait("Queued data with spaces.txt")

            tty.switch(b"\x1b[A")
            tty.wait("A unsent draft")
            tty.cmd("attachments")
            tty.wait("File  remove me.txt")
            tty.send(b"\x1b[B\x1b[3~")
            frame = last_complete_frame(tty.wait("File  keep.txt"))
            assert b"remove me.txt" not in frame and b"data with spaces.txt" not in frame, frame
            tty.send(b"\x07")
            tty.wait("A unsent draft")
            tty.send(b"\r")
            sent = watch(root, "session/prompt", lambda event: event["params"]["sessionId"] == "A")
            assert sent["params"]["prompt"] == [
                {"type": "text", "text": "A unsent draft"},
                {"type": "resource_link", "uri": (root / FIRST / "keep.txt").as_uri(), "name": "keep.txt"},
            ], sent
            (root / "complete-a").touch()

            tty.switch(b"\x1b[B")
            tty.wait("1 linked")
            tty.cmd("attachments")
            tty.wait("File  data with spaces.txt")
            tty.send(b"\x07")
            tty.wait("1 linked")
            tty.cmd("detach")
            tty.cmd("attachments")
            tty.wait("No queued attachments")
            tty.send(b"\x07")
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def schedule_in(tty, seconds, text):
    """Schedule `text` for the active buffer `seconds` from now through the schedule form and return its label."""
    tty.cmd("schedule-prompt")
    tty.wait("Schedule prompt")
    tty.send(b"\r", label="edit the scheduled time")
    # The text editor shows only the focused field, so the prompt field disappears.
    tty.wait_screen(lambda screen: screen.contains("Seconds are optional") and not screen.contains("Prompt (required)"),
                    "the time editor")
    # The lead starts once the editor is ready. One instant decides the entered date and time and the expected label,
    # and the explicit date makes a late entry fail instead of rolling over to the next day.
    target = time.localtime(time.time() + seconds)
    # Like schedule_time_label(), the label omits zero seconds.
    label = time.strftime("%a %Y-%m-%d %H:%M:%S %Z" if target.tm_sec else "%a %Y-%m-%d %H:%M %Z", target)
    tty.send(time.strftime("%Y-%m-%d %H:%M:%S", target).encode() + b"\r", label="enter the scheduled time")
    # The form shows the resolved date and zone before confirmation.
    tty.wait("Sends at " + label, strip_sgr=True)
    tty.send(b"\x1b[B\r\x15" + text.replace("\n", "\x0a").encode() + b"\r", label="enter the prompt")
    tty.send(b"\x1b[B\r", label="schedule the prompt")
    tty.wait("Prompt scheduled for " + label, strip_sgr=True)
    return label


def scheduled_prompts(executable):
    with TemporaryDirectory(prefix="mitten-scheduled-prompts-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, screen=True)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.wait_created("second folder")
            tty.send(b"B draft")
            tty.wait("B draft")
            schedule_in(tty, 4, "resume\nnow")

            # The prompt goes to B while A is active, and neither draft changes.
            tty.switch(b"\x1b[A")
            tty.wait(READY)
            tty.send(b"A draft")
            tty.wait("A draft")
            sent = watch(root, "session/prompt", lambda event: event["params"]["sessionId"] == "B")
            assert sent["params"]["prompt"] == [{"type": "text", "text": "resume\nnow"}], sent
            tty.wait("Sent the scheduled prompt for", strip_sgr=True)
            assert not any(event.get("method") == "session/prompt" and event["params"]["sessionId"] == "A"
                           for event in records(root)), records(root)

            # A busy target is reported instead of sent, and its text is offered again.
            tty.switch(b"\x1b[B")
            tty.wait("B draft")
            schedule_in(tty, 3, "again")
            tty.switch(b"\x1b[A")
            tty.wait("A draft")
            tty.wait("Did not send the scheduled prompt for", strip_sgr=True)
            prompts = [event for event in records(root) if event.get("method") == "session/prompt"]
            assert len(prompts) == 1, prompts
            (root / "complete-b").touch()
            tty.switch(b"\x1b[B")
            tty.wait("was not sent because the agent is busy", strip_sgr=True)
            tty.cmd("schedule-prompt")
            tty.wait("again")
            tty.send(b"\x1b", label="leave the schedule form")

            # A pending schedule is shown in the status view and can be cancelled.
            label = schedule_in(tty, 3600, "later")
            tty.cmd("status")
            tty.wait(label, strip_sgr=True)
            tty.send(b"\x07")
            tty.cmd("cancel-scheduled-prompt")
            tty.wait("Cancelled the prompt scheduled for", strip_sgr=True)
            tty.cmd("cancel-scheduled-prompt")
            tty.wait("No prompt is scheduled for this session", strip_sgr=True)

            # Closing a buffer cancels its schedule: nothing is sent and the other buffer stays usable after the due time.
            schedule_in(tty, 3, "never sent")
            tty.send(b"\x03k", label="close B")
            tty.wait("y discard and close", strip_sgr=True)
            tty.send(b"y")
            watch(root, "session/close", lambda event: event["params"]["sessionId"] == "B")
            tty.wait("A draft")
            time.sleep(4)
            tty.send(b" still usable")
            tty.wait("A draft still usable")
            prompts = [event for event in records(root) if event.get("method") == "session/prompt"]
            assert len(prompts) == 1, prompts
            tty.close()
        finally:
            tty.cleanup()


def overrides_and_empty(executable):
    with TemporaryDirectory(prefix="mitten-buffer-keys-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "mitten" / "keybindings.yml").write_text(
            'bindings:\n  "C-x b": switch-session\n  "C-x C-b": ""\n  "C-x t": switch-session\n'
            '  "C-x k": close-session\n', encoding="utf-8")
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.send(b"\x18b")
            tty.wait("Switch session · all directories")
            tty.send(b"\x07\x18\x02")
            tty.wait("Unbound key sequence C-x C-b")
            tty.send(b"\x18t")
            tty.wait("Open sessions")
            tty.send(b"\x07\x18k")
            tty.wait("No open sessions")
            watch(root, "session/close")
            tty.close()
        finally:
            tty.cleanup()


def write_preset(root, mode, settings=None):
    config = root / "mitten" / "config.yml"
    editor = json.dumps([sys.executable, FIXTURE_PATH, "--edit"])
    args = json.dumps([FIXTURE_PATH, "--agent"])
    agent_settings = "".join(f"      {key}: {json.dumps(value)}\n" for key, value in (settings or {}).items())
    config.write_text(f"""editor: {editor}
agents:
  fixture:
    command: {json.dumps(sys.executable)}
    args: {args}
    connection-mode: {mode}
""" + ("    agent-settings:\n" + agent_settings if agent_settings else ""), encoding="utf-8")


def exited(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return True
    return False


def settle(fixture):
    """After Mitten has exited, wait for every agent process in the log to exit so that the log is complete."""
    pids = {event["pid"] for event in fixture.all()}
    eventually(lambda: all(exited(pid) for pid in pids), describe=lambda: f"agents {sorted(pids)} to exit")


def dedicated_tui(executable):
    with TemporaryDirectory(prefix="mitten-dedicated-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, "per-session")
        tty = Terminal(executable, root, preset=True, mode="per-session", log=True, screen=True)
        try:
            tty.wait(READY)
            tty.send(b"Start A\r")
            tty.wait("Job A started")
            first = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "A")
            tty.cmd("new-session ../second folder")
            tty.wait_created("second folder")
            tty.send(b"Start B\r")
            tty.wait("Job B started")
            second = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "B")
            assert first["pid"] != second["pid"], records(root)
            assert not any(e.get("method") == "mock/finished" for e in records(root))
            assert not exited(first["pid"]) and not exited(second["pid"])
            assert watch(root, "session/new", lambda e: e["pid"] == first["pid"])["params"]["cwd"] == str(root / FIRST)
            assert watch(root, "session/new", lambda e: e["pid"] == second["pid"])["params"]["cwd"] == str(root / SECOND)

            os.kill(first["pid"], signal.SIGTERM)
            tty.switch(b"\x1b[A")
            # The switcher's status column also shows Disconnected and it draws a prompt separator, so match the
            # status row and the double separator of the conversation view on one coherent screen.
            screen = tty.wait_screen(lambda screen: conversation(screen) and "══" in screen.lines[-4]
                                     and screen.lines[-1].startswith("Disconnected"), "A's disconnected conversation")
            assert screen.contains("Agent connection 1 · Agent disconnected"), screen.text()
            tty.cmd("restart-agent")
            tty.wait("Replayed A")
            replacement = watch(root, "session/load", lambda e: e["params"]["sessionId"] == "A")
            assert replacement["pid"] not in {first["pid"], second["pid"]}, records(root)
            eventually(lambda: exited(first["pid"]))
            assert not exited(second["pid"])
            (root / "complete-b").touch()
            watch(root, "mock/finished", lambda e: e["session"] == "B")
            tty.switch(b"\x1b[B")
            tty.wait("Job B completed")

            tty.send(b"\x03b")
            watch(root, "session/list", lambda e: e["pid"] == second["pid"] and e["id"] > second["id"])
            tty.send(b"\x13First workspace")
            tty.wait("First workspace")
            tty.send(b"\r")
            tty.wait("Replayed A")
            assert len([e for e in records(root) if e.get("method") == "session/load"]) == 1

            (root / "fail-open").touch()
            tty.cmd("new-session ../saved folder")
            failed = watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SAVED))
            eventually(lambda: exited(failed["pid"]))
            tty.wait("Could not open the session")
            assert len([e for e in records(root) if e.get("method") == "session/new" and
                        e["params"]["cwd"] == str(root / SAVED)]) == 1

            tty.send(b"\x03b")
            tty.wait("Open sessions")
            tty.send(b"\x1b[B\x1b[B\x04")
            tty.send(b"\x07")
            tty.send(b"\x03k")
            eventually(lambda: exited(replacement["pid"]))
            tty.wait("Job B completed")
            tty.send(b"\x03k")
            tty.wait("No open sessions")
            eventually(lambda: exited(second["pid"]))

            tty.send(b"\x03b")
            catalog = watch(root, "session/list", lambda e: e["pid"] not in
                            {first["pid"], second["pid"], replacement["pid"], failed["pid"]})
            tty.wait("Saved workspace")
            assert not any(e["pid"] == catalog["pid"] and e.get("method") in
                           {"session/new", "session/load", "session/resume"} for e in records(root))
            tty.send(b"\x07")
            tty.wait("No open sessions")
            assert not exited(catalog["pid"])
            tty.cmd("new-session")
            tty.wait(READY)
            final_child = watch(root, "session/new", lambda e: e["pid"] == catalog["pid"])
            tty.close()
            eventually(lambda: exited(final_child["pid"]))

            generation_by_directory = {}
            with (root / "protocol.log").open(encoding="utf-8") as protocol_log:
                for record_line in protocol_log:
                    record = json.loads(record_line)
                    message = record["message"]
                    if record["direction"] == "send" and message.get("method") == "session/new":
                        generation_by_directory[message["params"]["cwd"]] = record["generation"]
            assert generation_by_directory[str(root / FIRST)] != generation_by_directory[str(root / SECOND)]
            assert len(generation_by_directory) == 3
            assert all(exited(event["pid"]) for event in records(root) if event.get("method") == "initialize")
        finally:
            tty.cleanup()


def shared_rejection(executable):
    with TemporaryDirectory(prefix="mitten-shared-rejection-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, "shared")
        tty = Terminal(executable, root, preset=True, mode="per-session")
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait("Could not open the session")
            opens = [e for e in records(root) if e.get("method") == "session/new"]
            assert len(opens) == 2 and opens[0]["pid"] == opens[1]["pid"], opens
            assert len([e for e in records(root) if e.get("method") == "initialize"]) == 1
            tty.close()
        finally:
            tty.cleanup()


def catalog_isolation(executable):
    with TemporaryDirectory(prefix="mitten-catalog-isolation-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root)
        fixture = tty.fixture
        try:
            tty.wait(READY)
            # Holds claim requests on arrival. Establish that the startup listing has arrived, so that only the
            # switcher queries below can be held.
            fixture.wait(method="session/list")
            first = fixture.hold("first-switcher-query", "session/list", params={})
            tty.send(b"\x03b")
            tty.wait("Loading sessions")
            first_query = first.received()
            tty.send(b"\x07Continue during catalog\r")
            tty.wait("Job A started")
            prompt = fixture.wait(method="session/prompt")
            assert prompt["seq"] > first_query["seq"] and prompt["pid"] == first_query["pid"], fixture.summary()

            second = fixture.hold("second-switcher-query", "session/list", params={})
            tty.send(b"\x03b")
            second.received()
            first.release(result={"sessions": [{"sessionId": "old", "title": "Obsolete catalog entry"}]})
            first.replied()
            second.release(result={"sessions": [{"sessionId": "latest", "title": "Latest catalog entry"}]})
            result = tty.wait("Latest catalog entry")
            assert b"Obsolete catalog entry" not in result
            tty.send(b"\x07")
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def catalog_search(executable):
    # The catalog view is shared by both ACP versions. This runs on v2, so the delete capability reaches the switcher
    # through v2 negotiation and saved sessions reopen with session/resume. The AcpV1 and AcpV2 tests cover each
    # version's list paging, delete, and reopen requests.
    version = 2
    with TemporaryDirectory(prefix="mitten-catalog-search-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "catalog-search").touch()
        (root / "first alias").symlink_to(root / FIRST, target_is_directory=True)
        tty = Terminal(executable, root, version=version, screen=True, create=False)
        try:
            tty.wait_text("Local Keeper")
            tty.send(b"\x1bv")
            tty.wait_screen(lambda screen: screen.highlighted("Untitled session"), "saved row selected at startup")
            tty.send(b"n")
            tty.wait_created("/first")
            recent = watch(root, "session/list")
            tty.send(b"\x03b")
            first = watch(root, "session/list", lambda event: event["id"] > recent["id"])
            assert first["params"] == {}, first
            frame = last_complete_frame(tty.wait("Local Keeper"))
            assert "Switch session · all directories".encode() in frame, frame[-3500:]
            # Long paths are shortened from the left, so match the tail that survives at any temporary path length.
            # The exact cwd of the request is asserted through the session/list parameters.
            assert os.fsencode(f"{root.name}/{FIRST}") in frame, frame[-3500:]
            assert b"Local Alpha" in frame and b"Local Keeper" in frame, frame[-3500:]
            assert frame.index(b"Local Alpha") < frame.index(b"Local Keeper") < frame.index(b"Other catalog entry") < frame.index(b"Unknown directory") < frame.index(b"Untitled session"), frame[-3500:]

            tty.send(b"\x1bv")
            tty.wait_screen(lambda screen: screen.highlighted("Untitled session"), "last row after paging down")
            tty.send(b"\x1bp")
            tty.wait_screen(lambda screen: screen.highlighted("New session"), "first row after paging up")
            tty.send(b"\x13XLoCaL")
            tty.wait("No matches on loaded pages")
            assert not any(e.get("params", {}).get("cursor") for e in records(root)), records(root)
            tty.send(b"\x01\x04")
            tty.wait("Local Keeper")
            tty.send(b"\x0e\x13")
            frame = last_complete_frame(tty.wait("Local Needle"))
            listing = b"\n".join(row.split("│".encode())[0] for row in frame.splitlines())
            assert listing.index(b"Local Needle") < listing.index(b"Local Alpha") < listing.index(b"Local Keeper")
            page = watch(root, "session/list", lambda e: e["params"].get("cursor") == "page-two")
            assert page["params"] == {"cursor": "page-two"}, page

            tty.send(b"\x01Ddrne\x0b")
            tty.wait_text("Search Ddrne")
            tty.fixture.expect_none(method="session/delete")
            tty.send(b"\x01\x0bLOCAL KEEPER")
            tty.wait_screen(lambda screen: screen.highlighted("Local Keeper"), "selected search result")
            tty.send(b"\x07")
            tty.wait_screen(lambda screen: screen.highlighted("Local Keeper") and screen.contains("D remove"),
                            "selected saved session after leaving search")
            tty.send(b"d\x1b[3~\x18dy")
            tty.fixture.expect_none(method="session/delete")
            tty.send(b"Dy")
            review = tty.wait_text("y remove")
            assert review.contains("Remove this session from the session list?"), review.numbered()
            assert review.contains("Local Keeper") and review.contains("catalog-kept-"), review.numbered()
            assert review.contains("-unique-end"), review.numbered()
            tty.fixture.expect_none(method="session/delete")
            tty.send(b"n")
            tty.wait_text("D remove")
            tty.send(b"D")
            tty.wait_text("y remove")
            tty.resize(24, 80)
            review = tty.wait_text("PgUp/PgDn review session")
            assert not review.contains("y remove") and not review.contains("-unique-end"), review.numbered()
            # A y sent with the page key cannot confirm before the bottom of the long ID has been drawn.
            tty.send(b"y\x1b[6~y")
            review = tty.wait_text("y remove")
            assert review.contains("-unique-end"), review.numbered()
            tty.fixture.expect_none(method="session/delete")
            tty.send(b"y")
            assert watch(root, "session/delete")["params"] == {"sessionId": LONG_CATALOG_ID}
            tty.wait_screen(lambda screen: screen.contains("C-s search") and not screen.contains("Local Keeper"),
                            "saved session removed")
            tty.resize(27, 108)

            tty.send(b"\x13PAGE-TWO-ID\r")
            reopen = "session/resume"
            saved = watch(root, reopen)
            assert saved["params"]["sessionId"] == "page-two-id", saved
            assert saved["params"]["cwd"] == str(root / FIRST), saved
            tty.wait("Replayed page-two-id")

            tty.send(b"\x03b\t\x13SECOND FOLDER")
            tty.wait("No matches on loaded pages")
            tty.send(b"\t")
            tty.wait("Other catalog entry")
            tty.send(b"\x07")
            tty.wait("Untitled session")
            tty.send(b"\x13MISSING-ID\r")
            tty.wait("Enter the directory for saved session missing-id")
            assert not any(e.get("params", {}).get("sessionId") == "missing-id" and e.get("method") == reopen
                           for e in records(root)), records(root)
            tty.send(b"\r")
            tty.wait("Enter keep value")
            tty.send(os.fsencode(root / SECOND) + b"\r\x0e\r")
            missing = watch(root, reopen, lambda e: e["params"]["sessionId"] == "missing-id")
            assert missing["params"]["cwd"] == str(root / SECOND), missing
            tty.wait("Replayed missing-id")
            tty.close()
        finally:
            tty.cleanup()


def rename_sessions(executable):
    with TemporaryDirectory(prefix="mitten-rename-unsupported-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, size=(24, 80))
        try:
            tty.wait(READY)
            tty.send(b"\x03r")
            tty.wait("This agent does not support renaming sessions.")
            tty.send(b"\x03b")
            frame = last_complete_frame(tty.wait("Esc close", strip_sgr=True))
            assert b"r rename" not in re.sub(SGR, b"", frame), frame[-2000:]
            tty.send(b"r")
            tty.wait("This agent does not support renaming sessions.")
            tty.send(b"\x07")
            tty.close()
            assert not any(e.get("method") == "session/set_title" for e in records(root)), records(root)
        finally:
            tty.cleanup()

    with TemporaryDirectory(prefix="mitten-rename-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "supports-titles").touch()
        tty = Terminal(executable, root, size=(24, 80))
        renames = lambda: [e for e in records(root) if e.get("method") == "session/set_title"]
        try:
            tty.wait(READY)
            tty.send(b"Hold A\r")
            tty.wait("Job A started")
            tty.send(b"Draft kept")
            tty.wait("Draft kept")

            tty.cmd("rename-session")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Enter rename", strip_sgr=True)))
            assert b"Rename session" in frame and b"Title First workspace" in frame, frame[-3000:]
            tty.send(b"\x01\x0b   \r")
            tty.wait("Enter a title.")
            tty.send(b"x\x07")
            tty.wait("Draft kept")
            assert not renames(), renames()

            tty.cmd("rename-session")
            tty.wait("Rename session")
            tty.send(b"\x01\x0b  Renamed   A \r")
            assert watch(root, "session/set_title")["params"] == {"sessionId": "A", "title": "  Renamed   A "}
            tty.wait("Renamed the session to Renamed A")
            assert not any(e.get("method") == "session/cancel" for e in records(root)), records(root)

            tty.send(b"\x03b")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Saved workspace")))
            assert b"Renamed A" in frame and b"r rename" in frame, frame[-3000:]
            tty.send(b"\x1b[B")
            tty.send(b"r")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Enter rename", strip_sgr=True)))
            assert b"Title Saved workspace" in frame, frame[-3000:]
            tty.send(b"\x01\x0breject me\r")
            tty.wait("Agent error -32602: Title rejected")
            tty.send(b"r")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Enter rename", strip_sgr=True)))
            assert b"Title Saved workspace" in frame, frame[-3000:]
            tty.send(b"\x01\x0bSaved   C\r")
            tty.wait("Renamed the session to Saved C")
            assert renames()[-1]["params"] == {"sessionId": "C", "title": "Saved   C"}, renames()
            assert len(renames()) == 3, renames()
            tty.send(b"\x13Saved workspace")
            tty.wait("No matching saved sessions")
            tty.send(b"\x07")
            tty.wait("C-s search", strip_sgr=True)
            assert not any(e.get("method") == "session/load" for e in records(root)), records(root)

            tty.send(b"\r")
            loaded = watch(root, "session/load")
            assert loaded["params"]["sessionId"] == "C", loaded
            tty.wait("Replayed C")
            tty.switch(b"\x1b[A")
            tty.wait("Draft kept")
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()

    # A rename from the startup catalog keeps its reply when opening a session promotes that connection.
    with TemporaryDirectory(prefix="mitten-rename-promoted-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "supports-titles").touch()
        title = Fixture(root).hold("rename-c", "session/set_title", session="C")
        tty = Terminal(executable, root, size=(24, 80), create=False)
        try:
            tty.wait("Saved workspace")
            tty.send(b"\x1b[B\x1b[B")
            tty.send(b"r")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Enter rename", strip_sgr=True)))
            assert b"Title Saved workspace" in frame, frame[-3000:]
            tty.send(b"\x01\x0bHeld C\r")
            assert title.received()["params"] == {"sessionId": "C", "title": "Held C"}
            tty.wait("Renaming the session")
            tty.send(b"\r")
            assert watch(root, "session/load")["params"]["sessionId"] == "C"
            tty.wait("Replayed C")
            title.release()
            tty.wait("Renamed the session to Held C")
            tty.close()
        finally:
            tty.cleanup()


def combined_switcher(executable):
    # The combined switcher is shared by both ACP versions. This runs on v1, where saved sessions reopen with
    # session/load; CatalogSearch runs the catalog view on v2.
    version = 1
    with TemporaryDirectory(prefix="mitten-combined-switcher-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=version, home=root)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait_created("/second folder")
            tty.send(b"\x03b")
            frame = last_complete_frame(tty.wait("Saved sessions"))
            plain = re.sub(SGR, b"", frame)
            lines = [line.rstrip() for line in plain.split(b"\r\n")]
            assert sum(b"Ready" in line.split("│".encode())[0] for line in lines) == 2, frame
            assert b"Updated" in plain and b"Open sessions" in plain
            divider = "│".encode()
            details = [line.split(divider, 1)[1].rstrip() for line in lines if divider in line]
            assert details[:4] == [b"Title", b"Second workspace", b"", b"Directory"], details
            agent = details.index(b"Agent")
            directory_rows = details[4:agent - 1]
            assert directory_rows and all(row and row == row.lstrip() for row in directory_rows), details
            assert details[agent - 1] == b"", details
            tty.send(b"\x1b")
            tty.wait(SHOW_CURSOR.decode())
            tty.send(b"Background work\r")
            tty.wait("Job B started")
            running = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "B")
            tty.switch(b"\x1b[A")
            tty.wait("/first")
            tty.send(b"kept draft\nsecond draft")
            tty.wait("second draft")

            (root / "switch-paged").touch()
            tty.send(b"\x03b")
            frame = last_complete_frame(tty.wait("No saved sessions on this page"))
            prompt_rows = ["› kept draft".encode(), b"  second draft"]
            assert [re.sub(SGR, b"", row).rstrip() for row in frame.split(b"\r\n")[-4:-2]] == prompt_rows, frame
            tty.send(b"\x0e\x04")
            tty.wait("Wait until this session is idle")
            tty.send(b"\x13XSECOND FOLDER")
            tty.wait("No matching open sessions")
            tty.send(b"\x01\x04")
            tty.wait("Second workspace", strip_sgr=True)
            tty.send(b"\t")
            frame = last_complete_frame(tty.wait("Switch session · current directory"))
            assert "Switch session · current directory".encode() in frame and b"SECOND FOLDER" in frame, frame
            assert [re.sub(SGR, b"", row).rstrip() for row in frame.split(b"\r\n")[-4:-2]] == prompt_rows, frame
            assert SHOW_CURSOR in frame, frame
            tty.send(b"\t")
            tty.wait("Second workspace", strip_sgr=True)
            tty.send(b"\x07")
            tty.wait("C-s search", strip_sgr=True)
            tty.send(b"\x13\x13")
            frame = last_complete_frame(tty.wait("Saved workspace"))
            assert frame.find(b"Open sessions") < frame.find(b"Saved sessions") < frame.find(b"Saved workspace"), frame
            assert sum(b"Second workspace" in line.split("│".encode())[0] for line in re.sub(SGR, b"", frame).splitlines()) == 1, frame
            lines = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", frame).split(b"\r\n")
            saved_heading = next(i for i, line in enumerate(lines) if b"Saved sessions" in line)
            assert not lines[saved_heading - 1].split(divider, 1)[0].strip(), frame
            assert b"~/saved folder" in lines[saved_heading + 1], frame
            assert any(b"Second workspace" in line and b"Running" in line for line in lines)
            assert b"Ready \xc2\xb7 unseen" not in b"\n".join(lines), frame

            (root / "complete-b").touch()
            tty.wait("Ready · unseen", strip_sgr=True)
            tty.send(b"\x13sEcOnD wOrKsPaCe\r")
            tty.wait("Job B completed")

            tty.send(b"\x03b")
            tty.wait("No saved sessions on this page")
            tty.send(b"\x13SAVED")
            tty.wait("No matches on loaded pages")
            tty.send(b"\t\x13")
            tty.wait("No matching saved sessions")
            tty.send(b"\t")
            frame = last_complete_frame(tty.wait("Saved workspace"))
            assert "Switch session · all directories".encode() in frame, frame
            assert b"SAVED" in frame and b"Second workspace" not in frame, frame
            tty.send(b"\x04\r")
            tty.wait("Replayed C")
            load = watch(root, "session/load")
            assert load["pid"] == running["pid"], load
            assert load["params"]["sessionId"] == "C" and load["params"]["cwd"] == str(root / SAVED), load
            assert not any(e.get("method") == "session/close" for e in records(root))
            tty.send(b"\x03b")
            tty.wait("Open sessions", strip_sgr=True)
            tty.send(b"\x07")
            tty.wait("Replayed C")
            tty.send(b"\x03b")
            tty.wait("Open sessions")
            tty.send(b"\x10\x10\x04")
            tty.wait("Discard unsent draft")
            tty.send(b"y")
            watch(root, "session/close", lambda e: e["params"]["sessionId"] == "A")
            tty.wait("C-d close", strip_sgr=True)
            tty.send(b"\x04")
            watch(root, "session/close", lambda e: e["params"]["sessionId"] == "B")
            tty.send(b"\x07")
            tty.wait("Replayed C")
            tty.close()
        finally:
            tty.cleanup()


def echo_row(frame):
    return re.sub(ANSI_CSI, b"", frame.split(b"\r\r\n")[-1]).strip()


def background_notices(executable):
    # The notices read the published state that both ACP versions share. This runs on v1; the AcpV2 tests cover
    # how a v2 idle state completes a turn and how a v2 form becomes a pending request.
    with TemporaryDirectory(prefix="mitten-background-notices-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, screen=True)

        def session_view(text, echo):
            # The notice belongs to the conversation's echo row, the last row. Match it with the view's content.
            return tty.wait_screen(lambda screen: conversation(screen) and screen.contains(text) and
                                   echo(screen.lines[-1]), f"{text!r} with the expected echo row")

        try:
            tty.wait(READY)
            creation = tty.fixture.hold("create-b", "session/new")
            tty.cmd("new-session ../second folder")
            creation.received()
            # The new buffer shows its directory and an empty draft while setup is still waiting for the agent, so
            # neither proves that the session accepts a prompt.
            pending = tty.wait_screen(lambda screen: conversation(screen) and "/second folder" in screen.lines[-4],
                                      "the new buffer during setup")
            assert not pending.ready() and pending.contains("Type a prompt"), pending.text()
            creation.release()
            tty.wait_created("/second folder")
            tty.send(b"Hold B\r")
            tty.wait("Job B started")
            tty.switch(b"\x1b[A")
            session_view("/first", lambda echo: "completed" not in echo)

            (root / "complete-b").touch()
            session_view("/first", lambda echo: "● 1 completed" in echo)
            tty.switch(b"\x1b[B")
            session_view("Job B completed", lambda echo: "completed" not in echo)

            tty.switch(b"\x1b[A")
            session_view("/first", lambda echo: "completed" not in echo)
            tty.send(b"Hold A\r")
            tty.wait_text("Job A started")
            tty.switch(b"\x1b[B")
            session_view("Job B completed", lambda echo: "waiting" not in echo)
            (root / "request-a").touch()
            session_view("Job B completed", lambda echo: "! 1 waiting" in echo)
            tty.switch(b"\x1b[A")
            session_view("Approve job A", lambda echo: "waiting" not in echo)
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def echo_line_priority(executable, columns, shows_notice):
    with TemporaryDirectory(prefix="mitten-echo-priority-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, size=(27, columns))
        try:
            tty.wait(READY)
            tty.send(b"Priority draft")
            tty.wait("Priority draft")
            tty.cmd("new-session ../second folder")
            tty.wait_created("/second folder")
            tty.send(b"Hold B\r")
            tty.wait("Job B started")
            tty.switch(b"\x1b[A")
            tty.wait("Priority draft")
            (root / "complete-b").touch()
            tty.wait("1 completed")
            tty.cmd("start-event-trace")
            row = echo_row(last_complete_frame(tty.wait("Event tracing enabled")))
            assert (b"1 completed" in row) == shows_notice, row
            tty.close()
        finally:
            tty.cleanup()


def v2_permissions(executable):
    with TemporaryDirectory(prefix="mitten-v2-permissions-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "v2-permissions").touch()
        tty = Terminal(executable, root, version=2)

        def answer(request_id):
            return watch(root, None, lambda event: event.get("id") == request_id)

        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait_created("/second folder")
            tty.send(b"Trigger approvals\r")
            tty.wait("Job B started")
            (root / "request-permissions").touch()
            set_size(tty.fd, 24, 80)
            tty.wait("Permission request")
            assert not any(e.get("id") == "b-command" for e in records(root))
            set_size(tty.fd, 27, 108)
            frame = last_complete_frame(tty.wait("Review B command"))
            assert b"Review the requested operation." in frame and b'Command  "printf fixture"' in frame, frame
            directory = re.sub(SGR, b"", frame).split(b'Directory  "', 1)[1]
            border = rb" *" + "│".encode() + rb" *"
            assert re.sub(border, b"", b"".join(directory.splitlines())).startswith(os.fsencode(root / SECOND)), frame
            assert b"Review first A permission" not in frame, frame

            tty.send(b"\x03b")
            frame = last_complete_frame(tty.wait("Action required"))
            assert frame.count(b"Action required") >= 2, frame
            tty.send(b"\x1b[A\r")
            frame = last_complete_frame(tty.wait("Review first A permission"))
            assert b'Tool  "Read A notes"' in frame and b'a-notes.txt' in frame, frame
            tty.send(b"\x1b[B")
            tty.wait("\x1b[7m  Allow once")
            (root / "withdraw-a-permission").touch()
            frame = last_complete_frame(tty.wait("Review replacement A permission"))
            assert "Permission request · Withdrawn".encode() in frame, frame
            assert answer("a-first")["result"] == {"outcome": {"outcome": "cancelled"}}

            tty.send(b"\r")
            tty.wait("Review replacement A permission")
            assert not any(e.get("id") == "a-replacement" for e in records(root))
            tty.send(b"\x1b[B")
            tty.wait("\x1b[7m  Allow once")
            tty.send(b"\r")
            selected = answer("a-replacement")
            assert selected["result"] == {"outcome": {"outcome": "selected", "optionId": "allow-a-replacement"}}
            assert not any(e.get("id") == "b-command" for e in records(root))

            tty.switch(b"\x1b[B")
            tty.wait("Review B command")
            tty.send(b"\x1b[B\x1b[B")
            tty.wait("\x1b[7m  Reject once")
            tty.send(b"\r")
            rejected = answer("b-command")
            assert rejected["pid"] == selected["pid"]
            assert rejected["result"] == {"outcome": {"outcome": "selected", "optionId": "reject-b-command"}}
            tty.wait("Review an allow-only operation")
            tty.send(b"\x1b")
            assert answer("b-dismiss")["result"] == {"outcome": {"outcome": "cancelled"}}
            (root / "complete-b").touch()
            tty.wait("Job B completed")
            tty.close()
        finally:
            tty.cleanup()


def permission_review(executable, version):
    with TemporaryDirectory(prefix="mitten-permission-review-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=version)
        down, homeward, forward, enter = b"\x1b[B", b"\x1b[5~", b"\x1b[6~", b"\r"
        tall_name = "".join(f"Review row {row} ".ljust(106 if row == 1 else 108, "-") for row in range(1, 40))
        tall_name += "Review row 40"

        def request(request_id, title, names, raw_input=None):
            options = [{"optionId": f"{request_id}-{index}", "name": name, "kind": "allow_once"}
                       for index, name in enumerate(names)]
            tool = {"toolCallId": request_id, "title": title}
            if raw_input is not None:
                tool["rawInput"] = raw_input
            params = {"sessionId": "A", "options": options}
            if version == 1:
                params["toolCall"] = tool
            else:
                params.update(title=title, subject={"type": "tool_call", "toolCall": tool})
            return {"id": request_id, "method": "session/request_permission", "params": params}

        deliver = tty.fixture.deliver

        def expect_pending(request_id):
            tty.fixture.expect_none(method=None, id=request_id)

        def answer(request_id):
            return watch(root, None, lambda event: event.get("id") == request_id)["result"]

        def page(keys, row):
            tty.send(keys)
            prefix = "  " if row == 1 else "-*"
            return last_complete_frame(tty.wait(re.compile(rf"\x1b\[7m{prefix}Review row {row}".encode())))

        def read_to_end():
            # The reviewed range advances only when each page is rendered, so step one page at a time.
            for key, row in ((forward, 17), (forward, 28), (forward + enter, 40)):
                tty.send(key)
                tty.wait(f"Review row {row} ")

        try:
            tty.wait(READY)
            tty.send(b"Trigger review requests\r")
            tty.wait("Job A started")

            deliver(request("short", "Review a short choice", ("First choice", "Second choice"),
                            {"command": "printf fixture", "cwd": "/fixture", "sandbox": "workspace"}))
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Review a short choice")))
            assert frame.find(b"Job A started") < frame.find(b"Permission request"), frame
            assert b'Command  "printf fixture"' in frame and b'"sandbox"  "workspace"' in frame, frame
            assert b"Raw input" not in frame, frame
            tty.send(down + enter)
            tty.wait("\x1b[7m  First choice")
            expect_pending("short")
            tty.send(down + enter)
            tty.wait("\x1b[7m  Second choice")
            expect_pending("short")
            tty.send(b"d" + enter)
            frame = last_complete_frame(tty.wait("Raw input"))
            assert b'{"command": "printf fixture"' in frame, frame
            expect_pending("short")
            tty.send(b"d" + enter)
            tty.wait("\x1b[7m  Second choice")
            expect_pending("short")
            tty.send(enter)
            assert answer("short") == {"outcome": {"outcome": "selected", "optionId": "short-1"}}
            tty.wait("Permission request · Allow once")

            set_size(tty.fd, 24, 108)
            deliver(request("subject", "Review a long subject", ("Allow long subject",),
                            {f"scope-{index}": index for index in range(4)}))
            tty.wait("Review a long subject")
            tty.send(down + forward * 3 + enter)
            tty.wait("\x1b[7m  Allow long subject")
            expect_pending("subject")
            tty.send(homeward * 3)
            tty.wait("Review a long subject")
            tty.send(forward)
            tty.wait('"scope-1"')
            tty.send(forward)
            tty.wait('"scope-3"')
            tty.send(forward)
            tty.wait("\x1b[7m  Allow long subject")
            tty.send(enter)
            assert answer("subject") == {"outcome": {"outcome": "selected", "optionId": "subject-0"}}

            deliver(request("tall", "Review a tall choice", (tall_name, "Alternative")))
            tty.wait("Review a tall choice")
            frame = page(down + enter, 1)
            assert b"Review row 40" not in frame, frame
            expect_pending("tall")
            read_to_end()
            expect_pending("tall")
            page(homeward * 3 + enter, 1)
            expect_pending("tall")

            deliver({"method": "$/cancel_request", "params": {"requestId": "tall"}},
                    request("replacement", "Review the replacement choice", (tall_name, "Alternative")))
            frame = last_complete_frame(tty.wait("Review the replacement choice"))
            assert b"\x1b[7m" not in frame, frame
            assert answer("tall") == {"outcome": {"outcome": "cancelled"}}
            tty.send(enter)
            tty.wait("Review the replacement choice")
            expect_pending("replacement")
            page(down + enter, 1)
            expect_pending("replacement")
            read_to_end()
            expect_pending("replacement")
            tty.send(enter)
            assert answer("replacement") == {"outcome": {"outcome": "selected", "optionId": "replacement-0"}}

            if version == 2:
                deliver(request("dismiss", "Dismiss an unread tall choice", (tall_name,)))
                tty.wait("Dismiss an unread tall choice")
                page(down, 1)
                tty.send(b"\x1b")
                assert answer("dismiss") == {"outcome": {"outcome": "cancelled"}}

                set_size(tty.fd, 27, 108)
                command = request("command-controls", "Review the command bytes", ("Allow",))
                command["params"]["subject"] = {
                    "type": "command",
                    "command": "printf \tvalue\r\x1b]0;injected-title\x07\nnext \\t",
                    "cwd": "/fixture/path\tspace\\t\nchild",
                }
                deliver(command)
                frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Review the command bytes")))
                assert rb'Command  "printf \tvalue\r\u{1b}]0;injected-title\u{7}\n' in frame, frame
                assert rb'next \\t"' in frame and rb'Directory  "/fixture/path\tspace\\t\nchild"' in frame, frame
                assert b"\x1b]0;injected-title\x07" not in frame, frame
                tty.send(b"\x1b")
                assert answer("command-controls") == {"outcome": {"outcome": "cancelled"}}
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def contextual_form(executable):
    with TemporaryDirectory(prefix="mitten-contextual-form-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / FIRST / "data with spaces.txt").write_text("Attachment data", encoding="utf-8")
        tty = Terminal(executable, root, version=2, size=(24, 80))

        deliver = tty.fixture.deliver

        def expect_pending(request_id):
            tty.fixture.expect_none(method=None, id=request_id)

        try:
            tty.wait(READY)
            tty.send(b"Start form turn\r")
            tty.wait("Job A started")
            tty.cmd("new-session ../second folder")
            tty.wait("second folder")
            tty.send(b"Separate B draft")
            tty.wait("Separate B draft")
            tty.switch(b"\x1b[A")
            tty.wait("Job A started")
            tty.cmd("attach data with spaces.txt")
            tty.wait("Queued data with spaces.txt")
            tty.send(b"draft-tail\x01")
            tty.wait("draft-tail")

            question = {"id": "question-a", "method": "elicitation/create", "params": {
                "mode": "form", "sessionId": "A", "message": "Review run settings",
                "requestedSchema": {"type": "object", "required": ["a_count", "c_target"], "properties": {
                    "a_count": {"type": "integer", "title": "Count", "minimum": 1},
                    "b_enabled": {"type": "boolean", "title": "Enabled", "default": False},
                    "c_target": {"type": "string", "title": "Target", "enum": ["macOS", "Linux"], "default": "macOS"},
                    "d_steps": {"type": "array", "title": "Steps",
                                "items": {"type": "string", "enum": ["Build", "Test"]}},
                    "e_login": {"type": "string", "title": "Login", "writeOnly": True},
                    "f_label": {"type": "string", "title": "Label"},
                }}}}
            progress = {"method": "session/update", "params": {"sessionId": "A", "update": {
                "sessionUpdate": "agent_message", "messageId": "form-progress",
                "content": [{"type": "text", "text": "\n".join(f"Run progress {line:02}" for line in range(30))}],
            }}}
            deliver(progress, question)
            frame = last_complete_frame(tty.wait("Review run settings"))
            assert 0 <= frame.find(b"Run progress 29") < frame.find(b"Review run settings"), frame
            assert b"Run progress 00" not in frame, frame
            assert b"draft-tail" not in frame, frame
            # The fully laid out form leaves the transcript few rows, so scroll to the top of the conversation.
            tty.send(b"\x1bp" * 10)
            frame = last_complete_frame(tty.wait("Start form turn"))
            assert b"Review run settings" in frame and b"Run progress 29" not in frame, frame
            tty.send(b"\x1b>")
            tty.wait("Run progress 29")

            tty.send(b"0\t")
            tty.wait("Check the value for Count")
            tty.send(b"\x01\x0b3\r")
            tty.wait("Count (required)")
            expect_pending("question-a")
            # Down selects the next stacked choice and leaves the list after its last choice.
            tty.send(b"\t \t\x1b[B\t \x1b[B \x1b[B" + b"fixture-credential")
            frame = last_complete_frame(tty.wait("•" * len("fixture-credential"), strip_sgr=True))
            assert b"fixture-credential" not in frame and b"Linux" in frame, frame
            tty.send(b"\x1b[9;2u")
            tty.wait("[x] Test")
            # Up leaves the list above its first choice; Left and Right no longer change a choice.
            tty.send(b"\x1b[A\x1b[A\x1b[D")
            tty.wait("(*) Linux")
            tty.send(b"\t\t\t")
            tty.wait("Label")
            label = "Long label " + "世界" * 36 + " beyond visible width"
            tty.send(label.encode())
            tty.wait("beyond visible width")
            # Committing the value and moving to Submit in this batch must not answer the form.
            tty.send(b"\t\r")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait(highlighted_text(b"> Submit answer"))))
            assert b"Long label " in frame and "…".encode() in frame and b"beyond visible width" not in frame, frame
            expect_pending("question-a")
            # Leaving and reselecting the same action also requires it to be rendered again.
            tty.send(b"\x1b[Z\x01!\t\r\t")
            tty.wait(highlighted_text(b"> Decline"))
            expect_pending("question-a")
            tty.send(b"\x1b[Z")
            tty.wait(highlighted_text(b"> Submit answer"))
            # Return cannot confirm an action on a viewport that has not been drawn yet.
            tty.send(b"\x1b[5~\x1b[6~\r\x1b[5~")
            frame = last_complete_frame(tty.wait("Review run settings"))
            assert b"Submit answer" not in frame, frame
            expect_pending("question-a")
            tty.send(b"\r\x1b[6~")
            tty.wait(highlighted_text(b"> Submit answer"))
            expect_pending("question-a")

            tty.switch(b"\x1b[B")
            tty.wait("Separate B draft")
            # A second Return in the buffer-switch batch must wait for the restored form to be drawn.
            tty.send(b"\x03b")
            tty.wait("Open sessions")
            tty.send(b"\x1b[A\r\r")
            tty.wait(highlighted_text(b"> Submit answer"))
            expect_pending("question-a")

            tty.send(b"\x1b[5~")
            tty.wait("Review run settings")
            set_size(tty.fd, 24, 96)
            tty.wait(highlighted_text(b"> Submit answer"))
            tty.send(b"\r")
            answer = watch(root, None, lambda e: e.get("id") == "question-a")
            assert answer["result"] == {"action": "accept", "content": {
                "a_count": 3, "b_enabled": True, "c_target": "Linux",
                "d_steps": ["Build", "Test"], "e_login": "fixture-credential",
                "f_label": "!" + label,
            }}, answer

            frame = last_complete_frame(tty.wait("Elicitation · Answered"))
            assert b"draft-tail" in frame and b"fixture-credential" not in frame, frame
            tty.cmd("toggle-details")
            tty.wait("Space toggle")
            tty.send(b" \x1b>")
            frame = last_complete_frame(tty.wait("[redacted]"))
            assert b'Count  3' in frame and b'Target  "Linux"' in frame and b"fixture-credential" not in frame, frame
            (root / "complete-a").touch()
            tty.wait("Job A completed")
            (root / "complete-a").unlink()
            tty.send(b"kept ")
            tty.wait("kept draft-tail")
            tty.send(b"\r")
            followup = watch(root, "session/prompt", lambda e: e["params"]["prompt"][0]["text"] != "Start form turn")
            assert followup["params"]["prompt"][0]["text"] == "kept draft-tail", followup
            assert followup["params"]["prompt"][1]["uri"] == (root / FIRST / "data with spaces.txt").as_uri()

            def empty_form(request_id):
                return {"id": request_id, "method": "elicitation/create", "params": {
                    "mode": "form", "sessionId": "A", "message": f"Review {request_id}",
                    "requestedSchema": {"type": "object", "properties": {}},
                }}

            deliver(empty_form("withdrawn"))
            tty.wait(highlighted_text(b"> Submit answer"))
            tty.send(b"\t")
            tty.wait(highlighted_text(b"> Decline"))
            deliver({"method": "$/cancel_request", "params": {"requestId": "withdrawn"}}, empty_form("empty-accept"))
            assert watch(root, None, lambda e: e.get("id") == "withdrawn")["result"] == {"action": "cancel"}
            for action, keys in (("accept", b"\r"), ("decline", b"\t\r"), ("cancel", b"\x1b")):
                request_id = f"empty-{action}"
                if action != "accept":
                    deliver(empty_form(request_id))
                tty.wait(highlighted_text(b"> Submit answer"))
                tty.send(keys)
                if action == "decline":
                    tty.wait(highlighted_text(b"> Decline"))
                    expect_pending(request_id)
                    tty.send(b"\r")
                reply = watch(root, None, lambda e: e.get("id") == request_id)
                expected = {"action": action}
                if action == "accept":
                    expected["content"] = {}
                assert reply["result"] == expected, reply

            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def catalog_interactions(executable):
    with TemporaryDirectory(prefix="mitten-catalog-interactions-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "advertise-login").touch()
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            original = watch(root, "session/new")
            (root / "catalog-auth").touch()
            tty.send(b"\x03k")
            tty.wait("No open sessions")

            tty.wait("Sign in to list sessions")
            tty.send(b"\x13unmatched query")
            tty.wait("unmatched query")
            tty.send(b"\r")
            tty.wait("Fixture sign-in")
            catalog = watch(root, "session/list", lambda e: e["id"] > original["id"])
            assert catalog["params"] == {}, catalog
            tty.send(b"\r")
            tty.wait("Continue catalog login?")
            tty.send(b"\r")
            tty.wait("Review catalog link")
            login = watch(root, "authenticate")
            assert login["pid"] == catalog["pid"]
            answered = eventually(lambda: next((e for e in records(root) if e.get("id") == "catalog-login"), None))
            assert answered["pid"] == catalog["pid"] and answered["result"]["action"] == "accept", answered
            retry = watch(root, "session/list", lambda e: e["pid"] == catalog["pid"] and e["id"] > login["id"])
            assert retry["params"] == catalog["params"], retry

            tty.send(b"\x07")
            tty.wait("No matching saved sessions")
            tty.send(b"\x07")
            tty.wait("Signed-in catalog entry")
            canceled = eventually(lambda: next((e for e in records(root) if e.get("id") == "catalog-url"), None))
            assert canceled["pid"] == catalog["pid"] and canceled["result"]["action"] == "cancel", canceled
            tty.send(b"\x07")
            tty.wait("No open sessions")
            assert not exited(catalog["pid"])
            assert not any(e["pid"] == catalog["pid"] and e.get("id") != original["id"] and e.get("method") in {"session/new", "session/load"}
                           for e in records(root))
            tty.close()
        finally:
            tty.cleanup()


def catalog_during_turn_form(executable):
    with TemporaryDirectory(prefix="mitten-catalog-turn-form-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=2)
        try:
            tty.wait(READY)
            recent = watch(root, "session/list")
            tty.send(b"Start turn\r")
            tty.wait("Job A started")
            (root / "request-a").touch()
            tty.wait("Approve job A")
            tty.send(b"Unfinished turn value")
            tty.wait("Unfinished turn value")

            (root / "catalog-with-turn").touch()
            tty.send(b"\x03b")
            tty.wait("Answer question to list sessions")
            tty.send(b"\x13unmatched\r")
            tty.wait("Confirm catalog query?")
            tty.send(b"\x1b[13u")
            tty.wait("No matching saved sessions")
            tty.send(b"\x07")
            tty.wait("Catalog after answer")
            query = watch(root, "session/list", lambda e: e["id"] > recent["id"])
            responses = [e for e in records(root) if e.get("id") in {"catalog-over-turn", "question-a"}]
            assert [(e["id"], e["pid"], e["result"]) for e in responses] == [
                ("catalog-over-turn", query["pid"], {"action": "accept", "content": {}})
            ], responses

            tty.send(b"\x07")
            tty.wait("Unfinished turn value")
            tty.send(b" finished\t")
            tty.wait(highlighted_text(b"> Submit answer"))
            tty.send(b"\x1b[13u")
            answer = eventually(lambda: next((e for e in records(root) if e.get("id") == "question-a"), None))
            assert answer["pid"] == query["pid"], answer
            assert answer["result"] == {"action": "accept",
                                        "content": {"answer": "Unfinished turn value finished"}}, answer
            (root / "complete-a").touch()
            tty.wait("Job A completed")
            tty.close()
        finally:
            tty.cleanup()


def session_settings(executable, version):
    """New sessions open without a settings form, apply preset settings, and accept changes before the first prompt."""
    for precreation in (True, False):
        with TemporaryDirectory(prefix="mitten-session-settings-") as temporary:
            root = Path(temporary).resolve()
            setup(root)
            (root / "session-settings").touch()
            if precreation:
                (root / "supports-options").touch()
            write_preset(root, "shared", {"engine": "remote"})
            tty = Terminal(executable, root, preset=True, version=version, create=False, size=(24, 80), screen=True)
            fixture = tty.fixture
            try:
                tty.wait("Dated workspace")
                tty.send(b"\r")
                tty.wait_screen(conversation_ready, "the new conversation")
                created = watch(root, "session/new")
                if precreation:
                    # The preset value travels with the creation request after session/options.
                    fixture.expect_count(1, method="session/options")
                    assert [(entry["configId"], entry["value"]) for entry in created["params"]["configOptions"]] == \
                        [("engine", "remote")], created
                    fixture.expect_none(method="session/set_config_option")
                else:
                    fixture.expect_none(method="session/options")
                    assert "configOptions" not in created["params"], created
                    applied = watch(root, "session/set_config_option")
                    assert applied["params"]["value"] == "remote", applied
                fixture.expect_none(method="session/prompt")

                tty.cmd("session-settings")
                settings = tty.wait_screen(lambda screen: screen.highlighted("[ Done ]"), "session settings")
                assert settings.contains("Remote model"), settings.text()
                tty.send(b"\x10\r")
                tty.wait_screen(lambda screen: screen.contains("(*) Remote model"), "engine choices")
                tty.send(b"\x10\r")
                changed = watch(root, "session/set_config_option", lambda e: e["params"]["value"] == "local")
                tty.wait_screen(lambda screen: screen.contains("> Compute engine") and screen.contains("Local model"),
                                "updated engine")
                fixture.expect_none(method="session/prompt")
                tty.send(b"\x07")
                tty.wait_screen(lambda screen: conversation_ready(screen) and not screen.contains("Session settings"),
                                "the conversation")
                tty.send(b"hello\r")
                prompt = watch(root, "session/prompt")
                assert prompt["seq"] > changed["seq"], (prompt, changed)
                tty.close(confirm_running=True)
            finally:
                tty.cleanup()


def switcher_restart(executable):
    for restart, mode in (("restart-agent", "per-session"), ("restart-agent new", "shared")):
        with TemporaryDirectory(prefix="mitten-switcher-restart-") as temporary:
            root = Path(temporary).resolve()
            setup(root)
            write_preset(root, "shared" if mode == "per-session" else "per-session")
            if mode == "per-session":
                (root / "auth-first-open").touch()
            tty = Terminal(executable, root, preset=True, screen=True)
            fixture = tty.fixture
            try:
                original = watch(root, "session/new")
                if mode == "per-session":
                    tty.wait_text("Authentication required")
                    tty.send(b"\x03k")
                    tty.wait_text("No open sessions")
                    tty.cmd("new-session")
                    tty.wait_screen(conversation_ready, "the reopened conversation")
                    reopened = watch(root, "session/new", lambda e: e["id"] > original["id"])
                    assert reopened["pid"] == original["pid"], reopened
                else:
                    tty.wait_screen(conversation_ready, "the first conversation")
                before_close = fixture.mark()
                tty.send(b"\x03k")
                tty.wait_text("No open sessions")
                closed = fixture.wait(before_close, method="session/close")
                # The empty switcher opens the catalog. A shared preset lists on the idle connection, while a
                # per-session preset starts a catalog-only child. Wait for that listing so a late child start
                # is not counted as part of the failed restart below.
                catalog = fixture.wait(closed["seq"], method="session/list", params={})
                assert (catalog["pid"] == original["pid"]) == (mode == "per-session"), fixture.summary()
                # mode names the replacement preset: the original shared preset initializes once, while the original
                # per-session preset adds the catalog-only child.
                fixture.expect_count(1 if mode == "per-session" else 2, method="initialize")

                (root / "mitten" / "config.yml").write_text("agents: [broken", encoding="utf-8")
                before_restart = fixture.mark()
                tty.cmd(restart)
                tty.wait_text("Could not reload the agent preset")
                fixture.expect_none(before_restart, method="initialize")
                write_preset(root, mode)
                tty.cmd(restart)
                tty.wait_screen(conversation_ready, "the restarted conversation")
                fresh = watch(root, "session/new", lambda e: e["pid"] != original["pid"])
                assert fresh["params"]["cwd"] == str(root / FIRST), fresh
                eventually(lambda: exited(original["pid"]))

                tty.cmd("new-session ../second folder")
                second = watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
                assert (fresh["pid"] == second["pid"]) == (mode == "shared"), (fresh, second)
                tty.close()
                # The check after the failed restart cannot rule out a child whose initialize is still in flight.
                # Once Mitten and its agents have exited, the log is complete: the restart sequence started only
                # the replacement agents.
                settle(fixture)
                expected = [fresh["pid"]] if mode == "shared" else [fresh["pid"], second["pid"]]
                restarted = fixture.select(before_restart, method="initialize")
                assert [event["pid"] for event in restarted] == expected, fixture.summary(before_restart)
            finally:
                tty.cleanup()


def restart_owns_saved_target(executable):
    with TemporaryDirectory(prefix="mitten-restart-target-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "refuse-startup").touch()
        (root / "refuse-new-b").touch()
        tty = Terminal(executable, root, resume=True)
        try:
            tty.wait("Startup A refused")
            initial = watch(root, "session/load")
            assert initial["params"]["sessionId"] == "A" and initial["params"]["cwd"] == str(root / FIRST), initial
            tty.cmd("new-session ../second folder")
            tty.wait("Could not open the session")
            failed = watch(root, "session/new")
            assert failed["params"]["cwd"] == str(root / SECOND), failed
            tty.switch(b"\x1b[B")
            tty.wait("New B refused")
            tty.cmd("restart-agent")
            tty.wait(READY)
            new_b = watch(root, "session/new", lambda e: e["pid"] != failed["pid"])
            assert new_b["params"]["cwd"] == str(root / SECOND), new_b
            assert not any(e.get("method") == "session/load" and e["pid"] == new_b["pid"] for e in records(root))

            tty.switch(b"\x1b[A\x1b[A")
            tty.wait("Startup A refused")
            tty.cmd("restart-agent")
            tty.wait("Replayed A")
            retry_a = watch(root, "session/load", lambda e: e["pid"] != initial["pid"])
            assert retry_a["params"]["sessionId"] == "A" and retry_a["params"]["cwd"] == str(root / FIRST), retry_a
            assert retry_a["pid"] != new_b["pid"]
            tty.close()
        finally:
            tty.cleanup()


def close_rejected_startup_load(executable):
    with TemporaryDirectory(prefix="mitten-rejected-startup-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "refuse-startup").touch()
        tty = Terminal(executable, root, resume=True)
        try:
            tty.wait("Startup A refused")
            initial = watch(root, "session/load")
            assert initial["params"]["sessionId"] == "A", initial
            tty.send(b"\x03k")
            tty.wait("No open sessions")
            tty.cmd("new-session")
            tty.wait(READY)
            opened = watch(root, "session/new")
            assert opened["pid"] == initial["pid"], opened
            assert opened["params"]["cwd"] == str(root / FIRST), opened
            tty.close()

            replies = [e for e in records(root) if e.get("id") == "startup-load-permission"]
            assert len(replies) == 1 and replies[0]["pid"] == initial["pid"], replies
            assert replies[0]["result"] == {"outcome": {"outcome": "cancelled"}}, replies
        finally:
            tty.cleanup()


def pending_close(executable):
    with TemporaryDirectory(prefix="mitten-pending-close-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait("/second folder")
            tty.switch(b"\x1b[A")
            tty.wait("/first")
            first_close = tty.fixture.hold("first-close", "session/close", session="A")
            tty.send(b"\x03k")
            tty.wait("┄")
            first_close.received()
            tty.send(b"blocked first draft\r")
            tty.switch(b"\x1b[B")
            tty.send(b"Editable B draft")
            buffer_b = tty.wait("Editable B draft")
            assert b"blocked first draft" not in buffer_b, buffer_b[-3500:]

            first_close.release(error={"code": -32603, "message": "Close refused"})
            first_close.replied()
            tty.switch(b"\x1b[A")
            tty.wait("Close refused")
            tty.send(b"Editable A draft")
            buffer_a = tty.wait("Editable A draft")
            assert b"blocked first draft" not in buffer_a, buffer_a[-3500:]
            tty.send(b"\x01\x0b")
            second_close = tty.fixture.hold("second-close", "session/close", session="A")
            tty.send(b"\x03k")
            tty.wait("┄")
            second_close.received()
            tty.send(b"blocked final draft\r")
            tty.switch(b"\x1b[B")
            buffer_b = tty.wait("Editable B draft")
            assert b"blocked final draft" not in buffer_b, buffer_b[-3500:]

            second_close.release()
            second_close.replied()
            tty.send(b"\r")
            prompt = watch(root, "session/prompt")
            assert prompt["params"]["sessionId"] == "B", prompt
            assert prompt["params"]["prompt"] == [{"type": "text", "text": "Editable B draft"}], prompt
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def quit_confirmation(executable):
    with TemporaryDirectory(prefix="mitten-quit-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, "per-session")
        (root / "mitten" / "keybindings.yml").write_text('bindings: {"F2": quit}\n', encoding="utf-8")
        tty = Terminal(executable, root, preset=True, mode="per-session", screen=True)
        try:
            tty.wait(READY)
            first = watch(root, "session/new")
            tty.cmd("new-session ../second folder")
            tty.wait_created("/second folder")
            tty.send(b"Start job B\r")
            tty.wait("Job B started")
            tty.switch(b"\x1b[A")
            tty.wait("/first")
            tty.send(b"Unsent draft in A")
            tty.wait("Unsent draft in A")

            tty.send(b"\x18\x03")
            frame = last_complete_frame(tty.wait(QUIT_WARNING))
            assert b"y quit" in frame and b"Unsent draft in A" in frame, frame
            assert QUIT_WARNING + b" 1 session?" in frame and re.search(rb"  Second workspace +Running", re.sub(ANSI_CSI, b"", frame)), frame
            tty.send(b"\r\x18\x03n")
            frame = last_complete_frame(tty.wait("Unsent draft in A"))
            assert QUIT_WARNING not in frame, frame
            assert not any(e.get("method") == "session/cancel" for e in records(root))

            tty.cmd("quit")
            tty.wait(QUIT_WARNING)
            tty.send(b"\x1b")
            frame = last_complete_frame(tty.wait("Unsent draft in A"))
            assert QUIT_WARNING not in frame, frame
            tty.switch(b"\x1b[B")
            running = tty.wait("Job B started")
            assert "────".encode() in running, running
            tty.send(b"\x03\x03")
            tty.wait("┄")
            cancellation = watch(root, "session/cancel")
            assert cancellation["params"]["sessionId"] == "B", cancellation

            tty.send(b"\x1bOQ")
            tty.wait(QUIT_WARNING)
            tty.send(b"y")
            tty.wait(LEAVE_SCREEN)
            tty.check_exit()
            eventually(lambda: exited(first["pid"]))
            eventually(lambda: exited(cancellation["pid"]))
        finally:
            tty.cleanup()


def quit_idle_confirmation(executable):
    with TemporaryDirectory(prefix="mitten-quit-idle-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "mitten" / "config.yml").write_text("always-confirm-quit: true\n", encoding="utf-8")
        tty = Terminal(executable, root, screen=True)
        try:
            tty.wait_screen(conversation_ready, "idle conversation")
            tty.send(b"Unsent draft")
            tty.wait_text("Unsent draft")

            tty.key("C-x", "C-c")
            tty.wait_text("Quit Mitten?")
            tty.key("n")
            tty.wait_screen(lambda screen: conversation_ready(screen) and screen.contains("Unsent draft") and
                            not screen.contains("Quit Mitten?"), "idle conversation with the draft restored")

            tty.cmd("quit")
            tty.wait_text("Quit Mitten?")
            tty.key("y")
            tty.check_exit()
        finally:
            tty.cleanup()


def quit_waiting_confirmation(executable):
    with TemporaryDirectory(prefix="mitten-quit-waiting-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=2)
        try:
            tty.wait(READY)
            question = {"id": "idle-question", "method": "elicitation/create", "params": {
                "mode": "form", "sessionId": "A", "message": "Pick an idle option",
                "requestedSchema": {"type": "object", "properties": {"choice": {"type": "boolean", "title": "Choice"}}}}}
            tty.fixture.deliver(question)
            tty.wait("Pick an idle option")
            tty.send(b"\x18\x03")
            frame = re.sub(ANSI_CSI, b"", last_complete_frame(tty.wait(QUIT_WARNING)))
            assert QUIT_WARNING + b" 1 session?" in frame and b"Action required" in frame, frame
            tty.send(b"\x07")
            frame = last_complete_frame(tty.wait("Pick an idle option"))
            assert QUIT_WARNING not in frame, frame
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def matrix(executable, version, mode):
    """Run two concurrent turns, answer a question for the background session, and complete each turn in isolation.

    CTest runs v1 with per-session connections and v2 with both modes. Together they cover each version's question
    flow (a v1 permission, a v2 form whose draft survives switching) and reply routing on one shared connection and
    across dedicated agent processes. The v2 per-session run also covers startup replay on a dedicated child and form
    and idle updates attributed to the owning dedicated buffer, which no lower-layer test composes. The v1 shared run
    is omitted because SharedWorkflow and the v2 shared run cover a shared connection.
    """
    with TemporaryDirectory(prefix=f"mitten-v{version}-{mode}-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, mode)
        resume = version == 2
        tty = Terminal(executable, root, version=version, mode=mode, preset=True, resume=resume, screen=True)

        def session_view(*present, absent=(), ready=False):
            # The switcher also shows draft previews and statuses, so match the conversation view on one screen.
            return tty.wait_screen(
                lambda screen: (conversation_ready if ready else conversation)(screen) and
                all(map(screen.contains, present)) and not any(map(screen.contains, absent)),
                f"conversation with {present!r} without {absent!r}")

        try:
            startup = tty.wait(READY)
            initialized = watch(root, "initialize")
            assert initialized["params"]["protocolVersion"] == version, initialized
            if resume:
                opened = watch(root, "session/resume")
                assert opened["params"]["sessionId"] == "A", opened
                assert opened["params"]["replayFrom"] == {"type": "start"}, opened
                assert b"Replayed A" in startup, startup[-1500:]
            else:
                opened = watch(root, "session/new")
            assert opened["params"]["cwd"] == str(root / FIRST), opened

            tty.send(b"Matrix A\r")
            tty.wait("Job A started")
            first = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "A")
            tty.cmd("new-session ../second folder")
            tty.wait_created("second folder")
            second_open = watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.cmd("attach data with spaces.txt")
            tty.wait("Queued data with spaces.txt")
            tty.send(b"Matrix B\r")
            tty.wait("Job B started")
            second = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "B")
            assert second["pid"] == second_open["pid"]
            assert (first["pid"] == second["pid"]) == (mode == "shared")
            assert second["params"]["prompt"][0] == {"type": "text", "text": "Matrix B"}
            assert second["params"]["prompt"][1]["uri"] == (root / SECOND / "data with spaces.txt").as_uri()
            assert not any(e.get("method") == "mock/finished" for e in records(root))

            tty.send(b"\x03b")
            tty.wait("Saved workspace")
            first_spinner = (6, 1, False)
            second_spinner = (7, 1, True)
            tty.check_spinner_updates(first_spinner, second_spinner)

            (root / "request-a").touch()
            tty.wait("Action required")
            tty.check_spinner_updates(second_spinner)
            tty.send(b"\x1b[A\r")
            session_view("Approve job A")
            if version == 1:
                tty.send(b"\t")
                tty.wait("Allow once")
            else:
                tty.send(b"Matrix answer")
                tty.wait_text("Matrix answer")
                tty.switch(b"\x1b[B")
                session_view("Job B started", absent=("Approve job A", "Matrix answer"))
                tty.switch(b"\x1b[A")
                session_view("Approve job A", "Matrix answer")
                tty.send(b"\t")
                tty.wait(highlighted_text(b"> Submit answer"))
            tty.send(b"\x1b[13u")
            answer = eventually(lambda: next((e for e in records(root) if e.get("id") == "question-a"), None))
            assert answer["pid"] == first["pid"], answer
            if version == 1:
                assert answer["result"]["outcome"]["optionId"] == "allow-a", answer
            else:
                assert answer["result"] == {"action": "accept", "content": {"answer": "Matrix answer"}}, answer

            (root / "complete-b").touch()
            watch(root, "mock/finished", lambda e: e["session"] == "B")
            assert not any(e.get("method") == "mock/finished" and e["session"] == "A" for e in records(root))
            tty.switch(b"\x1b[B")
            session_view("Job B completed", absent=("Job A started",), ready=True)
            (root / "complete-a").touch()
            watch(root, "mock/finished", lambda e: e["session"] == "A")
            tty.switch(b"\x1b[A")
            # B completed before A is inspected, so its final reply must not have reached A's transcript.
            session_view("Job A completed", absent=("Job B started", "Job B completed"), ready=True)
            tty.close()
            for pid in {first["pid"], second["pid"]}:
                eventually(lambda: exited(pid))
        finally:
            tty.cleanup()


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[2] == "matrix":
        matrix(sys.argv[1], int(sys.argv[3]), sys.argv[4])
    elif len(sys.argv) > 2 and sys.argv[2] == "launchers":
        launchers(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "directory-selection":
        directory_selection(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "dedicated":
        dedicated_tui(sys.argv[1])
        shared_rejection(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "catalog-isolation":
        catalog_isolation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "catalog-search":
        catalog_search(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "rename-sessions":
        rename_sessions(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "combined-switcher":
        combined_switcher(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "scheduled-prompts":
        scheduled_prompts(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "v2-permissions":
        v2_permissions(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "background-notices":
        background_notices(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "echo-line-priority":
        echo_line_priority(sys.argv[1], int(sys.argv[3]), sys.argv[4] == "notice")
    elif len(sys.argv) > 2 and sys.argv[2] == "permission-review":
        permission_review(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "contextual-form":
        contextual_form(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "combined-catalog-interactions":
        catalog_interactions(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "catalog-during-turn-form":
        catalog_during_turn_form(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "switcher-restart":
        switcher_restart(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "session-settings":
        session_settings(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "restart-saved-target":
        restart_owns_saved_target(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "close-rejected-startup-load":
        close_rejected_startup_load(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "force-restart":
        forced_restart(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "pending-close":
        pending_close(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "quit-confirmation":
        quit_confirmation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "quit-idle-confirmation":
        quit_idle_confirmation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "quit-waiting-confirmation":
        quit_waiting_confirmation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "attachment-queue":
        attachment_queue(sys.argv[1])
    else:
        shared_tui(sys.argv[1])
        overrides_and_empty(sys.argv[1])
