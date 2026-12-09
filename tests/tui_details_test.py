import json
import os
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from pty_support import begin_session
from pty_support import ANSI_CSI, LEAVE_SCREEN, SYNC_BEGIN, TerminalOutput, last_complete_frame, mitten_pty, wait_for_file


def agent():
    def send(message):
        print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)

    session_count = 0

    def update(update_type, **fields):
        send({
            "method": "session/update",
            "params": {"sessionId": session_id, "update": {"sessionUpdate": update_type, **fields}},
        })

    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": 1}
        elif method == "session/new":
            session_count += 1
            result = {"sessionId": f"details-test-{session_count}"}
        else:
            assert method == "session/prompt", method
            session_id = request["params"]["sessionId"]
            if request["params"]["prompt"][0].get("text") == "clipboard":
                update("agent_message_chunk", content={"type": "text", "text": CLIPBOARD_REPLY})
                send({"id": request["id"], "result": {"stopReason": "end_turn"}})
                continue
            if session_id == "details-test-2":
                update("agent_thought_chunk", content={"type": "text", "text": "A second buffer thought"})
                update("agent_message_chunk", content={"type": "text", "text": "A second buffer reply"})
                send({"id": request["id"], "result": {"stopReason": "end_turn"}})
                continue
            assert session_id == "details-test-1"
            for ident, text in (("first", "Check the build"), ("second", "Inspect tests")):
                update("agent_thought_chunk", messageId=ident, content={"type": "text", "text": text})
            update("tool_call", toolCallId="job", title="ctest", kind="execute", status="in_progress")
            wait_for_file("finish")
            update("tool_call_update", toolCallId="job", status="completed", rawOutput={"exitCode": 0}, content=[{
                "type": "content",
                "content": {"type": "text", "text": "First output line\n" + "Passing\n" * 15 + "0 tests failed"},
            }])
            update("tool_call", toolCallId="expected-failure", title="Try an invalid argument", kind="execute",
                   status="failed", rawOutput={"exitCode": 2})
            result = {"stopReason": "end_turn"}
        send({"id": request["id"], "result": result})


def idle(frame):
    rows = frame.strip("\r\n").split("\n")
    return len(rows) >= 4 and "─" in rows[-4] and bool(rows[-2].strip()) and not rows[-1].strip()


def frame_with(terminal, marker):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        output = terminal.read_through(b"\0", deadline)
        frame = last_complete_frame(output).rpartition(SYNC_BEGIN)[2]
        plain = re.sub(ANSI_CSI, b"", frame).decode()
        if marker(plain) if callable(marker) else marker in plain:
            return plain
    raise AssertionError(f"Missing {marker!r} in terminal output")


def click_heading(fd, frame, heading):
    y = next(i for i, line in enumerate(frame.split("\n"), 1) if line.startswith(heading))
    os.write(fd, f"\x1b[<0;1;{y}M\x1b[<0;1;{y}m".encode())


CLIPBOARD_REPLY = "Select this sentence\n\n```cpp\n  // 世界\n  int n = 1;\n```"


def check_clipboard(fd, terminal, directory):
    target = Path(directory, "clipboard.txt")
    os.write(fd, b"clipboard\r")
    frame = frame_with(terminal, "int n = 1;")
    y, line = next((i, row) for i, row in enumerate(frame.split("\n"), 1) if "Select this sentence" in row)
    x = line.index("Select this sentence") + 1
    os.write(fd, f"\x1b[<0;{x};{y}M\x1b[<32;{x + 5};{y}M\x1b[<0;{x + 5};{y}m".encode())
    frame_with(terminal, "Select this sentence")
    assert not target.exists()
    os.write(fd, b"\x1bw")
    frame_with(terminal, "Copied transcript text")
    assert target.read_text(encoding="utf-8") == "Select"
    os.write(fd, b"\x07\x1bw")
    frame_with(terminal, "Select transcript text with the mouse first")
    for command, expected in [("copy-reply", CLIPBOARD_REPLY), ("copy-code", "  // 世界\n  int n = 1;\n")]:
        os.write(fd, f"\x1bx{command}\r".encode())
        frame_with(terminal, "Copied transcript text")
        assert target.read_text(encoding="utf-8") == expected
    os.write(fd, b"\x03i")
    frame = frame_with(terminal, "Session status")
    assert "int n = 1;" in frame.split("Session status")[0], frame
    os.write(fd, b"w")
    frame_with(terminal, "Copied information")
    copied = target.read_text(encoding="utf-8").splitlines()
    directory_line = next(line for line in copied if line.startswith("Session directory"))
    assert directory_line.endswith(Path(directory).name), copied
    assert "Protocol           ACP v1" in copied, copied
    os.write(fd, b"\x07")
    frame_with(terminal, lambda plain: "Session status" not in plain)
    os.write(fd, b"kill me\x15\x19")
    frame_with(terminal, "kill me")


def test(executable):
    """Drive detail levels through commands, keys, the mouse, and the picker, and keep each buffer's transcript.

    The transcript component tests cover what each level renders: thought groups, activity headings and outcomes,
    compact summaries, and the inline output limit. This scenario checks that terminal input reaches the transcript,
    that the draft survives each view, and that levels and toggles apply to the right buffer.
    """
    columns = 89
    with TemporaryDirectory(prefix="mitten-details-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        clipboard = json.dumps([sys.executable, __file__, "--clipboard"])
        (config / "config.yml").write_text(f"transcript-detail-level: expanded\nclipboard-command: {clipboard}\n",
                                           encoding="utf-8")
        command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
        with mitten_pty(command, cwd=directory, size=(25, columns), XDG_STATE_HOME=str(Path(directory, "state"))) as fd:
            begin_session(fd)
            terminal = TerminalOutput(fd)
            frame = frame_with(terminal, idle)
            lines = frame.strip("\r\n").split("\n")
            assert "─" in lines[-4] and "Ctx" not in lines[-4], frame
            assert lines[-1].strip() == "", frame
            os.write(fd, b"probe\r")
            frame = frame_with(terminal, "- Run ctest")
            assert "• Check the build" in frame, frame
            os.write(fd, b"\x1bxcollapse-all-details\r")
            frame = frame_with(terminal, "+ Run ctest")
            assert "Check the build" not in frame, frame

            os.write(fd, b"next draft")
            frame_with(terminal, "next draft")
            os.write(fd, b"\x18t")
            frame_with(terminal, "Enter/Space toggle")
            os.write(fd, b"\x1b[A\r")
            frame = frame_with(terminal, "- Thinking(2)")
            assert "• Check the build" in frame and "+ Run ctest" in frame, frame
            os.write(fd, b"\x07")
            frame = frame_with(terminal, "next draft")
            assert "Enter/Space toggle" not in frame, frame

            click_heading(fd, frame, "+ Run ctest")
            frame_with(terminal, "- Run ctest")
            Path(directory, "finish").touch()
            frame = frame_with(terminal, "✓ exit 0")
            assert "- Run ctest" in frame and "0 tests failed" in frame, frame
            assert not frame.strip("\r\n").split("\n")[-5].strip(), frame
            click_heading(fd, frame, "- Run ctest")
            frame = frame_with(terminal, "+ Run ctest")
            assert "- Thinking(2)" in frame and "0 tests failed" not in frame, frame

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
            os.write(fd, b"\x07\x07")
            frame_with(terminal, "next draft")

            os.write(fd, b"\x1b[Z")
            frame = frame_with(terminal, "Transcript details · compact")
            # The notice alone does not prove that the shortcut changed the level of the active transcript.
            assert "Succeeded - Run(1)" in frame and "Run ctest" not in frame and "next draft" in frame, frame
            os.write(fd, b"\x1b[9;2u")
            frame = frame_with(terminal, "Transcript details · expanded")
            assert "- Run ctest" in frame and "next draft" in frame, frame
            os.write(fd, b"\x1b[27;2;9~")
            frame = frame_with(terminal, "Transcript details · collapsed")
            assert "+ Run ctest" in frame and "0 tests failed" not in frame, frame

            os.write(fd, b"\x1bxexpand-all-details\r")
            frame_with(terminal, "Transcript details · expanded")
            os.write(fd, b"\x1bxcycle-all-details\r")
            frame_with(terminal, "Transcript details · collapsed")
            os.write(fd, b"\x1bxcompact-all-d\t\r")
            frame_with(terminal, "Transcript details · compact")
            os.write(fd, b"\x18t")
            frame_with(terminal, "Enter/Space toggle")
            os.write(fd, b"\r")
            frame = frame_with(terminal, "- Succeeded - Run(1)")
            assert "• Check the build" in frame, frame
            click_heading(fd, frame, "- Succeeded")
            frame = frame_with(terminal, "+ Succeeded - Run(1)")
            assert "• Check the build" not in frame, frame
            os.write(fd, b"\x07")
            frame_with(terminal, "next draft")

            os.write(fd, b"\x1bxnew-session\r")
            frame_with(terminal, "Create session")
            os.write(fd, b"\r")
            frame_with(terminal, "Type a prompt")
            os.write(fd, b"Second question\r")
            frame = frame_with(terminal, "A second buffer reply")
            assert "• A second buffer thought" in frame, frame
            os.write(fd, b"\x18b")
            frame_with(terminal, "Open sessions")
            os.write(fd, b"\x1b[A\r")
            frame = frame_with(terminal, "next draft")
            assert "Succeeded - Run(1)" in frame and "A second buffer reply" not in frame, frame
            os.write(fd, b"\x15")
            check_clipboard(fd, terminal, directory)
            os.write(fd, b"\x18\x03")
            terminal.read_through(LEAVE_SCREEN, time.monotonic() + 4)


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--clipboard":
        Path("clipboard.txt").write_bytes(sys.stdin.buffer.read())
    else:
        test(sys.argv[1])
