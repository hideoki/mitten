import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from pty_support import PtyTerminal, wait_for_file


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
            if request["params"]["prompt"][0].get("text", "").startswith("summary"):
                send({"id": request["id"], "result": {"stopReason": "end_turn"}})
                continue
            if request["params"]["prompt"][0].get("text") == "clipboard":
                update("agent_message_chunk", content={"type": "text", "text": CLIPBOARD_REPLY})
                send({"id": request["id"], "result": {"stopReason": "end_turn"}})
                continue
            prompt = request["params"]["prompt"][0].get("text")
            if prompt in ("install", "withdraw"):
                update("tool_call", toolCallId=prompt, title="make " + prompt, kind="execute",
                       status="pending", content=[{"type": "content",
                                                   "content": {"type": "text", "text": "Install plan line"}}])
                send({"id": "permission", "method": "session/request_permission", "params": {
                    "sessionId": session_id, "toolCall": {"toolCallId": prompt}, "options": [
                        {"optionId": "allow", "name": "Allow once", "kind": "allow_once"},
                        {"optionId": "reject", "name": "Reject once", "kind": "reject_once"},
                    ],
                }})
                if prompt == "withdraw":
                    # Ending the turn withdraws the request without input from the user.
                    wait_for_file("end-turn", timeout=20)
                    send({"id": request["id"], "result": {"stopReason": "end_turn"}})
                    answer = json.loads(sys.stdin.readline())
                    assert answer["result"]["outcome"]["outcome"] == "cancelled", answer
                    continue
                answer = json.loads(sys.stdin.readline())
                assert answer["id"] == "permission", answer
                Path("answer").write_text(answer["result"]["outcome"]["optionId"], encoding="utf-8")
                update("tool_call_update", toolCallId="install", status="completed")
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


def view(tty, *present, absent=()):
    """Wait for a screen that shows every text in present and none in absent, so a stale view cannot match."""
    description = f"{present!r} without {absent!r}" if absent else repr(present)
    return tty.wait_screen(lambda screen: all(map(screen.contains, present)) and
                           not any(map(screen.contains, absent)), description)


def click_heading(tty, screen, heading):
    y = next(row for row, line in enumerate(screen.lines, 1) if line.startswith(heading))
    tty.send(f"\x1b[<0;1;{y}M\x1b[<0;1;{y}m".encode(), label=f"click {heading!r}")


def begin_session(tty):
    tty.wait_text("Tab scope")
    tty.send(b"\r")


LONG_PROMPT_LINE = " ".join(f"word{index}" for index in range(60))
CLIPBOARD_REPLY = "Select this sentence\n\n```cpp\n  // 世界\n  int n = 1;\n```"


def check_clipboard(tty, directory):
    target = Path(directory, "clipboard.txt")

    def copied(expected):
        # The clipboard command runs in the background and Mitten rejects another copy until it reports the result.
        # Callers replace the notice before each copy, so this notice reports the copy that wrote the file.
        tty.wait_text("Copied transcript text")
        assert target.read_text(encoding="utf-8") == expected, target.read_text(encoding="utf-8")
        target.unlink()

    tty.send(b"clipboard\r")
    screen = tty.wait_text("int n = 1;")
    y = screen.row_of("Select this sentence") + 1
    x = screen.lines[y - 1].index("Select this sentence") + 1
    tty.send(f"\x1b[<0;{x};{y}M\x1b[<32;{x + 5};{y}M\x1b[<0;{x + 5};{y}m".encode(), label="drag over Select")
    tty.wait_screen(lambda screen: screen.highlighted("Select"), "the highlighted selection")
    assert not target.exists()
    tty.send(b"\x1bw")
    copied("Select")
    for command, expected in [("copy-reply", CLIPBOARD_REPLY), ("copy-code", "  // 世界\n  int n = 1;\n")]:
        tty.send(b"\x07\x1bw")
        tty.wait_text("Select transcript text with the mouse first")
        tty.send(f"\x1bx{command}\r".encode())
        copied(expected)
    # The status preview shortens this prompt to three rows. The copy keeps its line breaks,
    # indentation, and the trailing spaces of a Markdown hard break.
    tty.send(b"summary  \x0f    " + LONG_PROMPT_LINE.encode() + b"\x0fend\r")
    view(tty, "Type a prompt", "word59")
    tty.send(b"\x03i")
    screen = tty.wait_text("Session status")
    # The view overlays the transcript, which still shows the end of the last prompt above it.
    assert "  end" in screen.text().split("Session status")[0], screen.text()
    label = screen.row_of("Last prompt")
    preview = screen.lines[label + 1:label + 4]
    assert preview[0].startswith("│   summary") and preview[2].endswith("… │"), screen.numbered()
    tty.send(b"w")
    tty.wait_text("Copied information")
    copied_lines = target.read_text(encoding="utf-8").splitlines()
    directory_line = next(line for line in copied_lines if line.startswith("Session directory"))
    assert directory_line.endswith(Path(directory).name), copied_lines
    assert "Protocol           ACP v1" in copied_lines, copied_lines
    conversation = copied_lines[copied_lines.index("Conversation"):]
    assert conversation[1:6] == ["First prompt", "  probe", "Last prompt", "  summary  ", "      " + LONG_PROMPT_LINE], \
        copied_lines
    assert conversation[6] == "  end", copied_lines
    tty.send(b"\x07")
    view(tty, absent=("Session status",))
    tty.send(b"kill me")
    tty.wait_text("kill me")
    tty.send(b"\x15")
    view(tty, absent=("kill me",))
    tty.send(b"\x19")
    tty.wait_text("kill me")


def check_pending_permission(tty, directory):
    """Change transcript details while a permission request waits, then answer it with the earlier selection."""
    answer = Path(directory, "answer")

    def transcript(notice, *present, absent=()):
        # The request pane repeats the tool content, so only the rows above it show the transcript level.
        def check(screen):
            pane = screen.row_of("Permission request · Waiting")
            rows = screen.lines[:pane or 0]
            return (pane is not None and screen.contains(notice) and
                    all(any(text in row for row in rows) for text in present) and
                    not any(text in row for row in rows for text in absent))
        return tty.wait_screen(check, f"{notice!r}, transcript {present!r} without {absent!r}")

    tty.send(b"install\r")
    tty.wait_text("Reject once")
    tty.send(b"\x1b[B")
    tty.wait_screen(lambda screen: screen.highlighted("Allow once"), "the highlighted first choice")
    tty.send(b"\x1b[Z")
    transcript("Transcript details · expanded", "- Run make install", "Install plan line")
    # The recovery palette offers display commands during the request and leaves the request open.
    tty.send(b"\x1bxcollapse-all\t\r")
    screen = transcript("Transcript details · collapsed", "+ Run make install", absent=("Install plan line",))
    click_heading(tty, screen, "+ Run make install")
    screen = transcript("Reject once", "- Run make install", "Install plan line")
    assert screen.highlighted("Allow once"), screen.numbered()
    assert not answer.exists()
    tty.send(b"\r")
    view(tty, "Type a prompt", absent=("Reject once",))
    wait_for_file(answer)
    assert answer.read_text(encoding="utf-8") == "allow"

    # The display commands leave the recovery palette when the request ends. The selected command stays selected
    # rather than its index, which would be past the end of the shorter list.
    tty.send(b"withdraw\r")
    tty.wait_text("Reject once")
    tty.send(b"\x1bx\x1b[B\x1b[B\x1b[B")
    tty.wait_screen(lambda screen: screen.highlighted("debug-info") and screen.contains("collapse-all-details"),
                    "debug-info selected among the display commands")
    Path(directory, "end-turn").touch()
    tty.wait_screen(lambda screen: screen.highlighted("debug-info") and not screen.contains("collapse-all-details")
                    and not screen.contains("Reject once"), "debug-info selected without the display commands")
    tty.send(b"\r")
    tty.wait_text("Debug snapshot")
    tty.send(b"\x07")
    view(tty, "Type a prompt", absent=("Debug snapshot",))


def idle(screen):
    lines = screen.lines
    return len(lines) >= 4 and "─" in lines[-4] and bool(lines[-2].strip()) and not lines[-1].strip()


def test(executable):
    """Drive detail levels through commands, keys, the mouse, and the picker, and keep each buffer's transcript.

    The transcript component tests cover what each level renders: thought groups, activity headings and outcomes,
    compact summaries, and the inline output limit. This scenario checks that terminal input reaches the transcript,
    that the draft survives each view, and that levels and toggles apply to the right buffer.
    """
    with TemporaryDirectory(prefix="mitten-details-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        clipboard = json.dumps([sys.executable, __file__, "--clipboard"])
        (config / "config.yml").write_text(f"transcript-detail-level: expanded\nclipboard-command: {clipboard}\n",
                                           encoding="utf-8")
        command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
        tty = PtyTerminal(command, cwd=directory, size=(25, 89), name="transcript-details", screen=True,
                          startup=begin_session, XDG_STATE_HOME=str(Path(directory, "state")))
        try:
            screen = tty.wait_screen(idle, "the idle prompt")
            assert "Ctx" not in screen.lines[-4], screen.numbered()
            tty.send(b"probe\r")
            screen = view(tty, "- Run ctest", "• Check the build")
            tty.send(b"\x1bxcollapse-all-details\r")
            view(tty, "+ Run ctest", absent=("Check the build",))

            tty.send(b"next draft")
            tty.wait_text("next draft")
            tty.send(b"\x18t")
            tty.wait_text("Enter/Space toggle")
            tty.send(b"\x1b[A\r")
            view(tty, "- Thinking(2)", "• Check the build", "+ Run ctest")
            tty.send(b"\x07")
            screen = view(tty, "next draft", absent=("Enter/Space toggle",))

            click_heading(tty, screen, "+ Run ctest")
            tty.wait_text("- Run ctest")
            Path(directory, "finish").touch()
            screen = view(tty, "- Run ctest", "✓ exit 0", "0 tests failed")
            assert not screen.lines[-5].strip(), screen.numbered()
            click_heading(tty, screen, "- Run ctest")
            view(tty, "+ Run ctest", "- Thinking(2)", absent=("0 tests failed",))

            tty.send(b"\x13Check the build")
            tty.wait_text("Forward transcript search · Check the build")
            tty.send(b"\x12")
            tty.wait_text("Backward transcript search · Check the build")
            tty.send(b"\x07")
            view(tty, "next draft", absent=("transcript search",))

            tty.send(b"\x1bxtools\r")
            tty.wait_text("Tool calls")
            tty.send(b"\r")
            tty.wait_text("First output line")
            tty.send(b"\x07\x07")
            view(tty, "next draft", absent=("Tool calls",))

            # Three encodings of Shift-Tab cycle the level of the active transcript. The notice alone does not prove
            # that the level changed, so each wait also matches a marker of that level beside the draft.
            tty.send(b"\x1b[Z")
            view(tty, "Transcript details · compact", "Succeeded - Run(1)", "next draft", absent=("Run ctest",))
            tty.send(b"\x1b[9;2u")
            view(tty, "Transcript details · expanded", "- Run ctest", "next draft")
            tty.send(b"\x1b[27;2;9~")
            view(tty, "Transcript details · collapsed", "+ Run ctest", "next draft", absent=("0 tests failed",))

            tty.send(b"\x1bxexpand-all-details\r")
            tty.wait_text("Transcript details · expanded")
            tty.send(b"\x1bxcycle-all-details\r")
            tty.wait_text("Transcript details · collapsed")
            tty.send(b"\x1bxcompact-all-d\t\r")
            tty.wait_text("Transcript details · compact")
            tty.send(b"\x18t")
            tty.wait_text("Enter/Space toggle")
            tty.send(b"\r")
            screen = view(tty, "- Succeeded - Run(1)", "• Check the build")
            click_heading(tty, screen, "- Succeeded")
            view(tty, "+ Succeeded - Run(1)", absent=("• Check the build",))
            tty.send(b"\x07")
            view(tty, "next draft", absent=("Enter/Space toggle",))

            tty.send(b"\x1bxnew-session\r")
            # The new buffer shows its empty draft during setup, and the first buffer keeps its draft. An idle header
            # above the empty draft identifies the new session once it accepts prompts.
            tty.wait_screen(lambda screen: screen.ready() and screen.lines[-3].endswith("Type a prompt") and
                            not screen.contains("Switch session"), "the new session")
            tty.send(b"Second question\r")
            view(tty, "A second buffer reply", "• A second buffer thought")
            tty.send(b"\x18b")
            tty.wait_text("Open sessions")
            tty.send(b"\x1b[A\r")
            view(tty, "next draft", "Succeeded - Run(1)", absent=("Switch session", "A second buffer reply"))
            tty.send(b"\x15")
            view(tty, absent=("next draft",))
            check_pending_permission(tty, directory)
            check_clipboard(tty, directory)
            tty.send(b"\x18\x03", label="quit")
            assert tty.wait_exit() == 0, tty.status
        finally:
            tty.cleanup()


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--clipboard":
        Path("clipboard.txt").write_bytes(sys.stdin.buffer.read())
    else:
        test(sys.argv[1])
