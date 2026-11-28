import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import struct
import sys
import termios
from tempfile import TemporaryDirectory
import time

SYNC_BEGIN = b"\x1b[?2026h"
SYNC_END = b"\x1b[?2026l"
HIDE_CURSOR = b"\x1b[?25l"
SHOW_CURSOR = b"\x1b[?25h"
WHITE_CURSOR = b"\x1b]12;#ffffff\x1b\\"
RESET_CURSOR_COLOR = b"\x1b]112\x1b\\"
SGR = rb"\x1b\[[0-9;]+m"
PROMPT_STYLE = b"\x1b[1m\x1b[96m\x1b[49m"
MONOCHROME_PROMPT_STYLE = b"\x1b[1m"
COLOR_SGR = rb"\x1b\[(?:3[0-7]|4[0-7]|9[0-7]|10[0-7]|[34]8;[0-9;]+)m"
BACKGROUND_SGR = rb"\x1b\[(?:4[0-7]|10[0-7]|48;[0-9;]+)m"
RULE = "─".encode()
BRIGHT_RULE = b"\x1b[1m" + RULE * 4
ANSI_CSI = rb"\x1b\[[0-?]*[ -/]*[@-~]"


def options(running=False):
    def selector(option_id, category, label):
        return {"id": option_id, "category": category, "name": category, "type": "select", "currentValue": "val",
                "options": [{"value": "val", "name": label}]}

    result = [selector("engine", "model", "Quartz" if running else "Jade")]
    if running:
        result += [selector("effort", "thought_level", "Deep"), selector("approval", "permission", "Auto Review"),
                   selector("policy", "mode", "Planning"),
                   {"id": "pace", "category": "speed", "name": "Turbo", "type": "boolean", "currentValue": True}]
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


def set_size(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def wait_for_file(name, timeout=5):
    deadline = time.monotonic() + timeout
    path = Path(name)
    while not path.exists():
        assert time.monotonic() < deadline, name
        time.sleep(0.01)


def read_output(fd, deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0 or not select.select([fd], [], [], remaining)[0]:
        return b""
    try:
        return os.read(fd, 65536)
    except OSError as error:
        if error.errno != errno.EIO:
            raise
        return b""


def get_output(fd, duration, marker=None):
    output = bytearray()
    deadline = time.monotonic() + duration
    while data := read_output(fd, deadline):
        output.extend(data)
        if marker is not None and b"\0" in output.partition(marker)[2]:
            break
    if marker is not None:
        assert b"\0" in output.partition(marker)[2], f"Missing {marker!r} in {output[-3000:]!r}"
    return bytes(output)


class TerminalOutput:
    def __init__(self, fd):
        self.fd = fd
        self.pending = bytearray()

    def wait_for_file(self, path, timeout=5):
        deadline = time.monotonic() + timeout
        while not path.exists():
            now = time.monotonic()
            assert now < deadline, path
            # Keep the application writing to the PTY while waiting for its side effect.
            self.pending.extend(read_output(self.fd, min(now + 0.01, deadline)))

    def read_through(self, delimiter, deadline, *, after=b""):
        while True:
            start = self.pending.find(after)
            if start != -1:
                end = self.pending.find(delimiter, start + len(after))
                if end != -1:
                    end += len(delimiter)
                    output = bytes(self.pending[:end])
                    del self.pending[:end]
                    return output
            data = read_output(self.fd, deadline)
            assert data, f"Missing {delimiter!r} after {after!r} in {self.pending[-3000:]!r}"
            self.pending.extend(data)


def check_frame(terminal, marker, *, cursor=True):
    output = terminal.read_through(b"\0", time.monotonic() + 4, after=marker)
    frame = output[:-1].rsplit(b"\0", 1)[-1]
    prefix, begin, payload = frame.rpartition(SYNC_BEGIN)
    assert begin and prefix.count(SYNC_BEGIN) == prefix.count(SYNC_END), frame
    assert payload.startswith(HIDE_CURSOR) and payload.endswith(SYNC_END), frame
    assert marker in payload and (SHOW_CURSOR in payload) == cursor, frame
    assert re.findall(rb"\x1b\[(\d+) q", payload) == ([b"2"] if cursor else []), frame
    assert payload.count(SYNC_END) == 1, frame
    return payload


def check_prompt_frame(terminal, marker, prompt_style, *, input_height=1, working=False, cursor=True):
    frame = check_frame(terminal, marker, cursor=cursor)
    rows = frame.split(b"\r\n")
    header = rows[-3 - input_height]
    assert RULE in header, header
    assert (BRIGHT_RULE in header) == working, header
    assert not re.sub(ANSI_CSI, b"", rows[-4 - input_height]).strip(), rows[-5 - input_height:]
    prompt = rows[-2 - input_height:-2]
    assert prompt[0].startswith(prompt_style + "› ".encode()), prompt
    assert all(re.sub(SGR, b"", row).startswith(b"  ") for row in prompt[1:]), prompt
    assert not re.search(BACKGROUND_SGR, rows[-2]) and b"\x1b[7m" not in rows[-2], rows[-2]
    assert not re.search(COLOR_SGR, rows[-1]) and b"\x1b[7m" not in rows[-1], rows[-1]
    if prompt_style == MONOCHROME_PROMPT_STYLE:
        assert not re.search(COLOR_SGR, frame), frame
    return plain_rows(frame)


def plain_rows(frame):
    return [re.sub(ANSI_CSI, b"", row).decode().rstrip() for row in frame.split(b"\r\n")]


def check_animation(terminal, row):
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
            rule = track.partition(BRIGHT_RULE)
            assert rule[1] and b"\x1b[2m" in track and not re.search(COLOR_SGR, track), frame
            seen.add(rule[0].count(RULE))


def test(executable, spinner, palette="color"):
    glyphs = {"braille": "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏", "line": "|/-\\", "circle": "◐◓◑◒"}[spinner]
    monochrome = palette == "monochrome"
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
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 22, 89)
            command = [executable, "--acp-version", "1", *agent_args]
            env = dict(os.environ, TERM="xterm-256color", NO_COLOR="1" if monochrome else "", XDG_CONFIG_HOME=directory,
                       XDG_STATE_HOME=str(Path(directory, "state")))
            os.execve(executable, command, env)
        try:
            terminal = TerminalOutput(fd)
            terminal.read_through(WHITE_CURSOR, time.monotonic() + 4, after=b"\x1b[?1049h")
            rows = check_prompt_frame(terminal, b"[layout-probe]", prompt_style)
            if rows[-1] != "Ready":
                rows = check_prompt_frame(terminal, b"Ready", prompt_style)
            assert "Context" not in rows[-4] and rows[-2:] == [f"{agent_name} : Jade", "Ready"], rows[-4:]
            os.write(fd, b"probe\r")
            rows = check_prompt_frame(terminal, b"Context 18%", prompt_style, working=True)
            assert rows[-4].endswith("Context 18%"), rows[-4:]
            assert rows[-2].startswith(f"{agent_name} : Quartz Deep Turbo On"), rows[-2]
            assert rows[-2].endswith("Auto Review  Planning"), rows[-2]
            assert re.fullmatch(r"Running +\d+s", rows[-1]), rows[-1]
            check_animation(terminal, 19)

            set_size(fd, 17, 32)
            rows = check_prompt_frame(terminal, b"Running", prompt_style, working=True)
            assert all(len(row) == 32 for row in (rows[-4], rows[-2], rows[-1])), rows[-4:]
            assert "…" in rows[-4] and rows[-4].endswith("Context 18%"), rows[-4]
            check_animation(terminal, 14)

            set_size(fd, 17, 50)
            check_prompt_frame(terminal, b"Running", prompt_style, working=True)
            os.write(fd, b"\x18b")
            picker = check_prompt_frame(terminal, b"Open buffers", prompt_style, working=True, cursor=False)
            assert any(row.startswith("prompt-test-1  Running " + glyph) for row in picker for glyph in glyphs), picker
            assert picker[-3] == "› Type a prompt", picker[-4:]
            os.write(fd, b"\x1b")
            check_prompt_frame(terminal, SHOW_CURSOR, prompt_style, working=True)

            os.write(fd, b"next draft\nsecond line")
            rows = check_prompt_frame(terminal, b"second line", prompt_style, input_height=2, working=True)
            assert rows[-4] == "› next draft" and rows[-3] == "  second line", rows[-5:]
            check_animation(terminal, 13)
            os.write(fd, b"\x03")
            check_frame(terminal, b"C-c bindings")
            check_animation(terminal, 13)
            os.write(fd, b"\x07")
            check_frame(terminal, b"Running")
            os.write(fd, b"\x03\x03")
            check_prompt_frame(terminal, b"Cancelling", prompt_style, input_height=2, working=True)
            check_animation(terminal, 13)
            Path(directory, "finish-cancel").touch()
            rows = check_prompt_frame(terminal, b"cancelled", prompt_style, input_height=2)
            assert re.fullmatch(r"Ready · cancelled +\d+s", rows[-1]), rows[-1]
            assert not terminal.pending, terminal.pending
            idle_output = read_output(fd, time.monotonic() + 0.3)
            assert not idle_output, idle_output

            os.write(fd, b"\x1bx")
            check_frame(terminal, b"Local command")
            os.write(fd, b"\x1b")
            check_frame(terminal, b"next draft")

            if spinner == "braille" and not monochrome:
                check_session_timing(fd, terminal, directory, prompt_style, rows[-1])

            os.write(fd, b"\x18\x03")
            shutdown = terminal.read_through(b"\0", time.monotonic() + 4, after=b"\x1b[?1049l")
            assert RESET_CURSOR_COLOR in shutdown.partition(b"\x1b[?1049l")[0], shutdown
        except BaseException:
            os.kill(child, signal.SIGKILL)
            raise
        finally:
            _, status = os.waitpid(child, 0)
            os.close(fd)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status


def check_session_timing(fd, terminal, directory, prompt_style, cancelled_status):
    def switch(key):
        os.write(fd, b"\x18b")
        check_frame(terminal, b"Open buffers", cursor=False)
        os.write(fd, key + b"\r")

    Path(directory, "other").mkdir()
    os.write(fd, b"\x1bxnew-session other\r")
    rows = check_prompt_frame(terminal, b"other [layout-probe]", prompt_style)
    assert rows[-2:] == ["Fixture", "Ready"], rows[-4:]
    switch(b"\x1b[A")
    rows = check_prompt_frame(terminal, b"second line", prompt_style, input_height=2)
    assert rows[-1] == cancelled_status, rows[-1]

    os.write(fd, b"\x15\x7f\x15permission\r")
    frame = check_frame(terminal, b"Wait for approval", cursor=False)
    assert BRIGHT_RULE not in frame, frame
    assert plain_rows(frame)[-1].endswith("  0s"), frame
    tick = terminal.read_through(SYNC_END, time.monotonic() + 4, after=b"\x1b7\x1b[17;1H")
    assert b"1s" in tick and b"\x1b[14;" not in tick, tick

    switch(b"\x1b[B")
    rows = check_prompt_frame(terminal, b"other [layout-probe]", prompt_style)
    assert rows[-2:] == ["Fixture", "Ready"], rows[-4:]
    assert b"\x1b7" not in get_output(fd, 1.2), "Idle buffer received activity updates"
    switch(b"\x1b[A")
    rows = plain_rows(check_frame(terminal, b"Wait for approval", cursor=False))
    running_seconds = int(re.search(r"(\d+)s$", rows[-1])[1])
    assert running_seconds >= 2, rows[-1]

    os.write(fd, b"\t\r")
    rows = check_prompt_frame(terminal, b"Ready", prompt_style)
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
