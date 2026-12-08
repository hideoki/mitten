import json
import os
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from pty_support import begin_session
from pty_support import (ANSI_CSI, ENTER_SCREEN, HIDE_CURSOR, LEAVE_SCREEN, READY, RESET_CURSOR_COLOR, SGR,
                         SHOW_CURSOR, SYNC_BEGIN, SYNC_END, WHITE_CURSOR, TerminalOutput, find_marker_end, get_output,
                         last_complete_frame, mitten_pty, read_output, set_size, wait_for_file)

PROMPT_STYLE = b"\x1b[1m\x1b[92m\x1b[49m"
MONOCHROME_PROMPT_STYLE = b"\x1b[1m"
COLOR_SGR = rb"\x1b\[(?:3[0-7]|4[0-7]|9[0-7]|10[0-7]|[34]8;[0-9;]+)m"
BACKGROUND_SGR = rb"\x1b\[(?:4[0-7]|10[0-7]|48;[0-9;]+)m"
RULE = "─".encode()
BRIGHT_RULE = b"\x1b[1m" + RULE * 4


def options(running=False):
    def selector(option_id, category, label):
        return {"id": option_id, "category": category, "name": category, "type": "select", "currentValue": "val",
                "options": [{"value": "val", "name": label}]}

    speed = {"id": "pace", "category": "speed", "name": "Turbo", "type": "boolean", "currentValue": running}
    result = [selector("engine", "model", "Quartz" if running else "Jade"), speed]
    if running:
        result += [selector("effort", "thought_level", "Deep"), selector("approval", "permission", "Auto Review"),
                   selector("policy", "mode", "Planning")]
    return result


def agent():
    def send(**message):
        print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)

    def update(kind, **fields):
        send(method="session/update", params={"sessionId": session_id, "update": {"sessionUpdate": kind, **fields}})

    sessions = 0
    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        if method == "session/prompt":
            prompt_id = request["id"]
            session_id = request["params"]["sessionId"]
            text = request["params"]["prompt"][0]["text"]
            if text == "permission":
                send(id="approval", method="session/request_permission", params={"sessionId": session_id,
                     "toolCall": {"toolCallId": "approval", "title": "Wait for approval"},
                     "options": [{"optionId": "allow", "name": "Allow once", "kind": "allow_once"}]})
            elif text == "fail":
                send(id=prompt_id, error={"code": -32603, "message": "Fixture failure"})
            else:
                update("config_option_update", configOptions=options(running=True))
                update("usage_update", used=18, size=100)
        elif method == "session/cancel":
            wait_for_file("finish-cancel", timeout=10)
            send(id=prompt_id, result={"stopReason": "cancelled"})
        elif method == "initialize":
            send(id=request["id"], result={"protocolVersion": 1, "agentInfo": {"name": "Fixture", "version": "1"}})
        elif method == "session/new":
            sessions += 1
            send(id=request["id"], result={"sessionId": f"prompt-test-{sessions}",
                                          "configOptions": options() if sessions == 1 else []})
        elif method is None and request["id"] == "approval":
            send(id=prompt_id, result={"stopReason": "end_turn"})
        else:
            raise AssertionError(method)


def check_frame(terminal, marker, *, cursor=True):
    output = terminal.read_through(b"\0", time.monotonic() + 4, after=marker)
    frame = last_complete_frame(output)
    prefix, begin, payload = frame.rpartition(SYNC_BEGIN)
    assert begin and prefix.count(SYNC_BEGIN) == prefix.count(SYNC_END), frame
    assert payload.startswith(HIDE_CURSOR) and payload.endswith(SYNC_END), frame
    assert find_marker_end(payload, marker) >= 0 and (SHOW_CURSOR in payload) == cursor, frame
    assert re.findall(rb"\x1b\[(\d+) q", payload) == ([b"2"] if cursor else []), frame
    assert payload.count(SYNC_END) == 1, frame
    return payload


def check_prompt_frame(terminal, marker, prompt_style, *, input_height=1, working=False, cursor=True, keyed_hint=False,
                       notice=False):
    frame = check_frame(terminal, marker, cursor=cursor)
    rows = frame.split(b"\r\n")
    header = rows[-3 - input_height]
    assert RULE in header or "┄".encode() in header, header
    assert (BRIGHT_RULE in header) == working, header
    assert not re.sub(ANSI_CSI, b"", rows[-4 - input_height]).strip(), rows[-5 - input_height:]
    prompt = rows[-2 - input_height:-2]
    assert prompt[0].startswith(prompt_style + "› ".encode()), prompt
    assert all(re.sub(SGR, b"", row).startswith(b"  ") for row in prompt[1:]), prompt
    assert not re.search(BACKGROUND_SGR, rows[-2]) and b"\x1b[7m" not in rows[-2], rows[-2]
    assert not re.search(BACKGROUND_SGR, rows[-1]) and b"\x1b[7m" not in rows[-1], rows[-1]
    if keyed_hint and prompt_style != MONOCHROME_PROMPT_STYLE:
        assert b"Tab\x1b[38;5;248m\x1b[49m scope" in rows[-1], rows[-1]
    elif not notice:
        assert not re.search(COLOR_SGR, rows[-1]), rows[-1]
    if prompt_style == MONOCHROME_PROMPT_STYLE:
        assert not re.search(COLOR_SGR, frame), frame
    return plain_rows(frame)


def plain_rows(frame):
    return [re.sub(ANSI_CSI, b"", row).decode().rstrip() for row in frame.split(b"\r\n")]


def check_animation(terminal, row, *, cancelling=False):
    update = re.compile(re.escape(SYNC_BEGIN + f"\x1b7\x1b[{row};".encode()) + rb"\d+H(.*?)\x1b8"
                        + re.escape(SYNC_END), re.DOTALL)
    seen = set()
    deadline = time.monotonic() + 4
    while len(seen) < 2:
        assert time.monotonic() < deadline, f"Separator at row {row} did not animate: {seen!r}"
        frame = terminal.read_through(SYNC_END, deadline)
        if match := update.search(frame):
            assert b"\r\n" not in match[1], frame
            track = re.split(rb"\x1b\[\d+;\d+H", match[1], maxsplit=1)[0]
            glyph = "┄".encode() if cancelling else RULE
            highlight = (COLOR_SGR + rb"(?:" + SGR + rb")*" + glyph * 4 if cancelling else re.escape(BRIGHT_RULE))
            match = re.search(highlight, track)
            assert match and b"\x1b[2m" in track, frame
            if not cancelling:
                assert not re.search(COLOR_SGR, track), frame
            seen.add(track[:match.start()].count(glyph))


def test(executable, spinner, palette="color"):
    glyphs = {"braille": "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏", "line": "|/-\\", "circle": "◐◓◑◒"}[spinner]
    monochrome = palette == "monochrome"
    # One color braille run owns the whole lifecycle. The other runs only check their own glyphs, launch, and style.
    full = spinner == "braille" and not monochrome
    prompt_style = MONOCHROME_PROMPT_STYLE if monochrome else PROMPT_STYLE
    agent_name = "layout-preset" if spinner == "line" else "Fixture"
    with TemporaryDirectory(prefix="mitten-spinner-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        settings = f"spinner-type: {spinner}\n"
        agent_args = ["--", sys.executable, __file__, "--agent"]
        if spinner == "line":
            settings += (f"agents:\n  {agent_name}:\n    command: {json.dumps(sys.executable)}\n"
                         f"    args: {json.dumps([__file__, '--agent'])}\n")
            agent_args = [agent_name]
        (config / "config.yml").write_text(settings, encoding="utf-8")
        git = Path(directory, ".git")
        git.mkdir()
        (git / "HEAD").write_text("ref: refs/heads/layout-probe\n", encoding="utf-8")
        command = [executable, "--acp-version", "1", *agent_args]
        with mitten_pty(command, cwd=directory, size=(24, 89), NO_COLOR="1" if monochrome else "",
                        XDG_STATE_HOME=str(Path(directory, "state"))) as fd:
            terminal = TerminalOutput(fd)
            begin_session(fd)
            rows = check_prompt_frame(terminal, READY, prompt_style)
            assert "Ctx" not in rows[-4] and rows[-2:] == [f"{agent_name} : Jade", ""], rows[-4:]
            os.write(fd, b"probe\r")
            rows = check_prompt_frame(terminal, b"Ctx 18%", prompt_style, working=True)
            assert rows[-4].endswith("Ctx 18%"), rows[-4:]
            assert re.fullmatch(rf"{re.escape(agent_name)} : Quartz Deep Turbo +Auto Review  Planning", rows[-2]), rows[-2]
            assert re.fullmatch(r" +\d+s", rows[-1]), rows[-1]
            check_animation(terminal, 21)

            if full:
                set_size(fd, 24, 80)
                rows = check_prompt_frame(terminal, BRIGHT_RULE, prompt_style, working=True)
                assert all(len(row) == 80 for row in (rows[-4], rows[-2], rows[-1])), rows[-4:]
                assert rows[-4].endswith("Ctx 18%"), rows[-4]
                check_animation(terminal, 21)

            os.write(fd, b"\x18b")
            picker = check_prompt_frame(terminal, b"Open sessions", prompt_style, working=True, cursor=False,
                                        keyed_hint=True)
            assert any(row.startswith(glyph + " ") and "Running" in row for row in picker for glyph in glyphs), picker
            assert picker[-3] == "› Type a prompt", picker[-4:]
            os.write(fd, b"\x1b")
            check_prompt_frame(terminal, SHOW_CURSOR, prompt_style, working=True)

            if not full:
                os.write(fd, b"\x03\x03")
                check_prompt_frame(terminal, "┄".encode(), prompt_style)
                Path(directory, "finish-cancel").touch()
                check_prompt_frame(terminal, READY, prompt_style)
            else:
                os.write(fd, b"next draft\nsecond line")
                rows = check_prompt_frame(terminal, b"second line", prompt_style, input_height=2, working=True)
                assert rows[-4] == "› next draft" and rows[-3] == "  second line", rows[-5:]
                check_animation(terminal, 20)
                os.write(fd, b"\x03")
                check_frame(terminal, b"C-c bindings")
                check_animation(terminal, 20)
                os.write(fd, b"\x07")
                check_frame(terminal, BRIGHT_RULE)
                os.write(fd, b"\x03\x03")
                check_prompt_frame(terminal, "┄".encode(), prompt_style, input_height=2)
                check_animation(terminal, 20, cancelling=True)
                Path(directory, "finish-cancel").touch()
                rows = check_prompt_frame(terminal, READY, prompt_style, input_height=2)
                assert re.fullmatch(r" +\d+s", rows[-1]), rows[-1]
                assert not terminal.pending, terminal.pending
                idle_output = read_output(fd, time.monotonic() + 0.3)
                assert not idle_output, idle_output

                os.write(fd, b"\x1bx")
                check_frame(terminal, b"Local command")
                os.write(fd, b"\x1b")
                check_frame(terminal, b"next draft")

            if full:
                check_session_timing(fd, terminal, directory, prompt_style, rows[-1])

            os.write(fd, b"\x18\x03")
            shutdown = terminal.read_through(b"\0", time.monotonic() + 4, after=LEAVE_SCREEN)
            assert RESET_CURSOR_COLOR in shutdown.partition(LEAVE_SCREEN)[0], shutdown


def check_session_timing(fd, terminal, directory, prompt_style, cancelled_status):
    def switch(key):
        os.write(fd, b"\x18b")
        check_frame(terminal, b"Open sessions", cursor=False)
        os.write(fd, key + b"\r")

    branch_color = b"" if prompt_style == MONOCHROME_PROMPT_STYLE else b"\x1b[92m\x1b[49m"
    other_header = b"other\x1b[22m" + branch_color + b" [layout-probe]"
    Path(directory, "other").mkdir()
    os.write(fd, b"\x1bxnew-session other\r")
    check_frame(terminal, b"Create session", cursor=False)
    os.write(fd, b"\r")
    rows = check_prompt_frame(terminal, other_header, prompt_style)
    assert rows[-2:] == ["Fixture", ""], rows[-4:]
    switch(b"\x1b[A")
    rows = check_prompt_frame(terminal, b"second line", prompt_style, input_height=2)
    assert rows[-1] == cancelled_status, rows[-1]

    os.write(fd, b"\x15\x7f\x15permission\r")
    frame = check_frame(terminal, b"Wait for approval", cursor=False)
    assert "━━".encode() in frame and BRIGHT_RULE not in frame, frame
    assert plain_rows(frame)[-1].endswith("  0s"), frame
    tick = terminal.read_through(SYNC_END, time.monotonic() + 4, after=b"\x1b7\x1b[24;1H")
    assert b"1s" in tick and b"\x1b[21;" not in tick, tick

    switch(b"\x1b[B")
    rows = check_prompt_frame(terminal, other_header, prompt_style, notice=True)
    assert rows[-2][:7] == "Fixture" and rows[-1].strip() == "! 1 waiting", rows[-4:]
    assert b"\x1b7" not in get_output(fd, 1.2), "Idle buffer received activity updates"
    switch(b"\x1b[A")
    rows = plain_rows(check_frame(terminal, b"Wait for approval", cursor=False))
    running_seconds = int(re.search(r"(\d+)s$", rows[-1])[1])
    assert running_seconds >= 2, rows[-1]

    os.write(fd, b"\t")
    check_frame(terminal, b"\x1b[7m  Allow once", cursor=False)
    os.write(fd, b"\r")
    rows = check_prompt_frame(terminal, READY, prompt_style)
    assert int(re.search(r"(\d+)s$", rows[-1])[1]) >= running_seconds, rows[-1]
    os.write(fd, b"fail\r")
    rows = check_prompt_frame(terminal, b"prompt failed", prompt_style)
    assert re.fullmatch(r"Ready · prompt failed +0s", rows[-1]), rows[-1]
    assert b"\x1b7" not in get_output(fd, 0.4), "Failed prompt still updating"


if __name__ == "__main__":
    if sys.argv[1:] == ["--agent"]:
        agent()
    else:
        test(*sys.argv[1:])
