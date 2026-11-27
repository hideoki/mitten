import json
import os
from pathlib import Path
import pty
import signal
import sys
import termios
from tempfile import TemporaryDirectory
import time
import tty

sys.dont_write_bytecode = True
from tui_spinner_test import SYNC_BEGIN, SYNC_END, TerminalOutput, get_output, read_output, set_size, wait_for_file

ENTER_SCREEN = b"\x1b[?1049h"
LEAVE_SCREEN = b"\x1b[?1049l"


def agent():
    def send(message):
        print(json.dumps({"jsonrpc": "2.0", **message}))

    def chunk(kind, text):
        send({
            "method": "session/update",
            "params": {
                "sessionId": "editor-test",
                "update": {"sessionUpdate": kind, "content": {"type": "text", "text": text}},
            },
        })

    show_link = os.environ["MITTEN_TEST_EXTERNAL"] == "pager"
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": 1}
        elif method == "session/new":
            result = {"sessionId": "editor-test"}
        elif show_link:
            assert method == "session/prompt", method
            Path("fixture.txt").touch()
            chunk("agent_message_chunk", "Open [fixture](fixture.txt).")
            result = {"stopReason": "end_turn"}
            show_link = False
        else:
            assert method == "session/prompt", method
            wait_for_file("external-open")
            for _ in range(24_000):
                chunk("agent_thought_chunk", "x")
            chunk("agent_message_chunk", "Stream finished")
            result = {"stopReason": "end_turn"}
        send({"id": request["id"], "result": result})
        sys.stdout.flush()
        if Path("external-open").exists():
            Path("agent-finished").touch()


def external(mode, file):
    Path("external-open").touch()
    wait_for_file("agent-finished")
    if mode == "editor":
        Path(file).write_text("Edited while streaming", encoding="utf-8")
    else:
        assert Path(file).name == "fixture.txt"


def handoff_editor(mode, file):
    assert all(os.isatty(fd) for fd in (0, 1, 2))
    assert os.tcgetpgrp(0) == os.getpgrp()
    terminal = termios.tcgetattr(0)
    assert terminal[3] & termios.ICANON and terminal[3] & termios.ISIG
    assert Path(file).read_text(encoding="utf-8") == "draft before editing"
    if mode == "editor-tty":
        tty.setraw(0)
        os.write(1, ENTER_SCREEN + b"\x1b[2J\x1b[HStandalone terminal editor")
        assert os.read(0, 1) == b"q"
        os.write(1, LEAVE_SCREEN)
        # Leave altered termios behind to test recovery from an editor that fails to restore it.
    else:
        Path("handoff-ready").touch()
        if mode == "editor-interrupt":
            try:
                os.read(0, 1)
            except KeyboardInterrupt:
                sys.exit(130)
            raise AssertionError("expected a terminal interrupt")
        wait_for_file("handoff-release")
        if mode == "editor-failure":
            Path(file).write_text("discard this partial edit", encoding="utf-8")
            sys.exit(7)
    Path(file).write_text("edited draft 世界", encoding="utf-8")


def test_editor_handoff(executable, mode):
    with TemporaryDirectory(prefix="mitten-editor-screen-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        argv = json.dumps([sys.executable, __file__, "--handoff-editor", mode])
        (config / "config.yml").write_text(f"editor: {argv}\n", encoding="utf-8")
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 25, 100)
            command = [executable, "--acp-version", "1", "--no-prompt-history", "--",
                       sys.executable, __file__, "--agent"]
            os.execve(executable, command, dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory,
                                                MITTEN_TEST_EXTERNAL=mode))
        try:
            terminal = TerminalOutput(fd)
            terminal.read_through(b"\0", time.monotonic() + 4, after=b"Ready")
            os.write(fd, b"draft before editing")
            terminal.read_through(b"\0", time.monotonic() + 4, after=b"draft before editing")
            os.write(fd, b"\x18\x05")
            frozen = terminal.read_through(SYNC_END, time.monotonic() + 4, after=LEAVE_SCREEN)
            before_screen, entering, screen = frozen.partition(ENTER_SCREEN)
            assert entering and before_screen.index(SYNC_BEGIN) < before_screen.index(LEAVE_SCREEN), frozen
            assert b"draft before editing" in screen, frozen

            if mode == "editor-tty":
                terminal.read_through(b"Standalone terminal editor", time.monotonic() + 4)
                os.write(fd, b"q")
            else:
                wait_for_file(Path(directory, "handoff-ready"))
                # A waiting editor must leave the frozen view untouched.
                waiting = terminal.pending + read_output(fd, time.monotonic() + 0.15)
                assert LEAVE_SCREEN not in waiting, waiting
                if mode == "editor-interrupt":
                    os.write(fd, b"\x03")
                else:
                    Path(directory, "handoff-release").touch()

            marker = ("edited draft 世界".encode() if mode in {"editor-screen", "editor-tty"}
                      else b"Prompt editor cancelled." if mode == "editor-interrupt" else b"Prompt editor failed")
            resumed = terminal.read_through(b"\0", time.monotonic() + 5, after=marker)
            assert ENTER_SCREEN in resumed and LEAVE_SCREEN in resumed, resumed
            if mode in {"editor-failure", "editor-interrupt"}:
                assert b"draft before editing" in resumed and b"discard this partial edit" not in resumed, resumed

            os.write(fd, b"\x18\x03")
            terminal.read_through(LEAVE_SCREEN, time.monotonic() + 4)
        except BaseException:
            os.kill(child, signal.SIGKILL)
            raise
        finally:
            _, status = os.waitpid(child, 0)
            restored = termios.tcgetattr(fd)
            os.close(fd)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
        assert restored[3] & termios.ICANON and restored[3] & termios.ECHO and restored[3] & termios.ISIG, restored


def test(executable, mode):
    with TemporaryDirectory(prefix="mitten-editor-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        argv = json.dumps([sys.executable, __file__, "--external", mode])
        (config / "config.yml").write_text(f"{mode}: {argv}\n", encoding="utf-8")
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 22, 89)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            env = dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory, MITTEN_TEST_EXTERNAL=mode)
            os.execve(executable, command, env)
        try:
            get_output(fd, 4, b"Ready")
            if mode == "pager":
                os.write(fd, b"show link\r")
                get_output(fd, 4, b"Open [fixture](fixture.txt).")
            os.write(fd, b"probe\r")
            get_output(fd, 4, b"Running")
            if mode == "editor":
                os.write(fd, b"\x18\x05")
                output = get_output(fd, 7, b"Edited while streaming")
                assert b"Stream finished" in output, output
            else:
                os.write(fd, b"\x18l")
                get_output(fd, 4, b"fixture.txt")
                os.write(fd, b"\r")
                get_output(fd, 7, b"Ready")
                os.write(fd, b"\x07")
                output = get_output(fd, 4, b"Stream finished")
            assert b"Ready" in output and b"Disconnected" not in output, output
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
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--external":
        external(*sys.argv[2:])
    elif sys.argv[1] == "--handoff-editor":
        handoff_editor(*sys.argv[2:])
    elif sys.argv[2].startswith("editor-"):
        test_editor_handoff(*sys.argv[1:])
    else:
        test(*sys.argv[1:])
