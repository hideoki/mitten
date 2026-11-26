import json
import os
from pathlib import Path
import pty
import re
import signal
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from tui_spinner_test import SYNC_BEGIN, TerminalOutput, set_size, wait_for_file


def agent():
    def send(message):
        print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)

    def update(update_type, **fields):
        send({
            "method": "session/update",
            "params": {"sessionId": "details-test", "update": {"sessionUpdate": update_type, **fields}},
        })

    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": 1}
        elif method == "session/new":
            result = {"sessionId": "details-test"}
        else:
            assert method == "session/prompt", method
            for ident, text in (("first", "Check the build"), ("second", "Inspect tests")):
                update("agent_thought_chunk", messageId=ident, content={"type": "text", "text": text})
            update("tool_call", toolCallId="job", title="ctest", kind="execute", status="in_progress")
            wait_for_file("finish")
            update("tool_call_update", toolCallId="job", status="completed", rawOutput={"exitCode": 0}, content=[{
                "type": "content",
                "content": {"type": "text", "text": "First output line\n" + "Passing\n" * 15 + "0 tests failed"},
            }])
            result = {"stopReason": "end_turn"}
        send({"id": request["id"], "result": result})


def frame_with(terminal, marker):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        output = terminal.read_through(b"\0", deadline)
        frame = output[:-1].rpartition(SYNC_BEGIN)[2]
        plain = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", frame).decode()
        if marker in plain:
            return plain
    raise AssertionError(f"Missing {marker!r} in terminal output")


def click_heading(fd, frame, heading):
    y = next(i for i, line in enumerate(frame.split("\n"), 1) if line.startswith(heading))
    os.write(fd, f"\x1b[<0;1;{y}M\x1b[<0;1;{y}m".encode())


def test(executable):
    columns = 89
    with TemporaryDirectory(prefix="mitten-details-") as directory:
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 24, columns)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            os.execve(executable, command, dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory))
        try:
            terminal = TerminalOutput(fd)
            frame = frame_with(terminal, "Ready")
            lines = frame.splitlines()
            assert "─" * columns in lines, frame
            assert lines[-1].endswith("Ctx —"), frame
            os.write(fd, b"probe\r")
            frame = frame_with(terminal, "▸ Run ctest")
            assert "▸ Thinking(2)  Inspect tests" in frame and "Check the build" not in frame, frame

            os.write(fd, b"next draft")
            frame_with(terminal, "next draft")
            os.write(fd, b"\x18t")
            frame_with(terminal, "Enter/Space toggle")
            os.write(fd, b"\x1b[A\r")
            frame = frame_with(terminal, "▾ Thinking(2)")
            assert "• Check the build" in frame and "▸ Run ctest" in frame, frame
            os.write(fd, b"\x07")
            frame = frame_with(terminal, "next draft")
            assert "Enter/Space toggle" not in frame, frame

            click_heading(fd, frame, "▸ Run ctest")
            frame_with(terminal, "▾ Run ctest")
            Path(directory, "finish").touch()
            frame = frame_with(terminal, "✓ exit 0")
            assert "▾ Run ctest  ✓ exit 0" in frame and "0 tests failed" in frame, frame
            assert "First output line" not in frame, frame
            click_heading(fd, frame, "▾ Run ctest")
            frame = frame_with(terminal, "▸ Run ctest")
            assert "▾ Thinking(2)" in frame and "0 tests failed" not in frame, frame

            os.write(fd, b"\x13Check the build")
            frame_with(terminal, "Forward transcript search · Check the build")
            os.write(fd, b"\x12")
            frame_with(terminal, "Backward transcript search · Check the build")
            os.write(fd, b"\x07")
            frame = frame_with(terminal, "next draft")
            assert "transcript search" not in frame, frame

            os.write(fd, b"\x1bxtools\r")
            frame_with(terminal, "Tool calls")
            os.write(fd, b"\r")
            frame_with(terminal, "First output line")
            os.write(fd, b"\x18\x03")
            terminal.read_through(b"\x1b[?1049l", time.monotonic() + 4)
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
    else:
        test(sys.argv[1])
