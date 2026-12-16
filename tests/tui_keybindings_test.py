from base64 import b64decode
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from acp_mock import send, send_update
from pty_support import begin_session
from pty_support import RUNNING
from pty_support import begin_session
from pty_support import (LEAVE_SCREEN, READY, SGR, SHOW_CURSOR, PtyTerminal, TerminalOutput, get_output, highlighted_text,
                         last_complete_frame, mitten_pty, read_output, set_size, spawn_mitten, wait_for_file)


# An idle prompt header directly above an empty draft. A new buffer shows the empty draft during setup too, under a
# dashed header.
IDLE_EMPTY_DRAFT = re.compile(rb"\r\n(?![^\r\n]*" + re.escape(RUNNING) + rb")[^\r\n]*\x1b\[2m" + "─".encode() +
                              rb"[^\r\n]*\r+\n[^\r\n]*Type a prompt")


def wait_idle_empty_draft(terminal, timeout=4):
    """Return the first complete frame of a conversation with an idle header above an empty draft.

    The switcher draws the same rows below its list, so its frames do not count. Give the buffers that must not
    match a draft first: a new session shows its empty draft during setup under a dashed header.
    """
    deadline = time.monotonic() + timeout
    while True:
        frame = terminal.read_through(b"\0", deadline)
        if IDLE_EMPTY_DRAFT.search(frame) and b"Switch session" not in re.sub(SGR, b"", frame):
            return frame


def record_json(filename, value):
    pending = Path(filename + ".tmp")
    pending.write_text(json.dumps(value), encoding="utf-8")
    pending.rename(filename)


def agent(version):
    def update(kind, **fields):
        send_update("keybindings-test", kind, flush=False, **fields)

    prompts = []
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": version}
            if version == 2:
                result.update(info={"name": "Fixture", "version": "1"},
                              capabilities={"session": {"prompt": {"image": {}}}})
            else:
                result["agentCapabilities"] = {"promptCapabilities": {"image": True}}
        elif method == "session/new":
            result = {"sessionId": "keybindings-test"}
        elif method == "session/list":
            result = {"sessions": []}
        elif method == "session/prompt":
            prompt = request["params"]["prompt"]
            if version == 1 and prompt[0].get("text") == "trace-private-prompt":
                wait_for_file("release-trace-prompt")
            prompts.append(prompt)
            Path("prompts.json").write_text(json.dumps(prompts), encoding="utf-8")
            reply = f"Received prompt {len(prompts)}"
            if len(prompt) == 1 and prompt[0].get("text") == "scroll fixture":
                reply += "\n" + "\n".join(f"scroll-marker-{i:03}" for i in range(60))
            content = {"type": "text", "text": reply}
            if version == 2:
                message_id = f"user-{len(prompts)}"
                update("state_update", state="running")
                update("user_message", messageId=message_id, content=prompt)
                update("agent_message", messageId=f"agent-{len(prompts)}", content=[content])
                update("state_update", state="idle", stopReason="end_turn")
                result = {"messageId": message_id}
            else:
                update("agent_message_chunk", content=content)
                result = {"stopReason": "end_turn"}
        else:
            raise AssertionError(method)
        send({"id": request["id"], "result": result})


def prompt_file_agent():
    Path("agent-started").touch()
    # Keep numbering across agent restarts.
    recorded = Path("prompts.json")
    prompts = json.loads(recorded.read_text(encoding="utf-8")) if recorded.exists() else []
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": 1, "agentCapabilities": {"loadSession": True}}
        elif method == "session/new":
            if Path("hold-session").exists():
                wait_for_file("release-session", timeout=10)
            result = {"sessionId": "fresh"}
        elif method == "session/load":
            # Reject the first load of an unknown session once, as after a transient failure.
            if request["params"]["sessionId"] != "saved" and not Path("load-rejected").exists():
                Path("load-rejected").touch()
                send({"id": request["id"], "error": {"code": -32002, "message": "Session not found"}})
                continue
            result = {}
        elif method == "session/list":
            result = {"sessions": []}
        elif method == "session/prompt":
            session_id = request["params"]["sessionId"]
            prompts.append([session_id, request["params"]["prompt"][0]["text"]])
            record_json("prompts.json", prompts)
            send_update(session_id, "agent_message_chunk",
                        content={"type": "text", "text": f"Received prompt {len(prompts)}"})
            result = {"stopReason": "end_turn"}
        else:
            raise AssertionError(method)
        send({"id": request["id"], "result": result})


def workspace_roots_agent(version=1):
    session_count = 0
    id_key = "id" if version == 1 else "configId"
    config_options = [{id_key: category, "type": "select", "category": category, "name": category,
                       "currentValue": "initial", "options": [{"value": "initial", "name": label}]}
                      for category, label in (("model", "Quartz"), ("thought_level", "Standard"))]

    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            info = {"name": "workspace-fixture", "version": "1"}
            capabilities = {"additionalDirectories": {}, "list": {}, "close": {}, "systemPrompt": {}}
            result = {"protocolVersion": version}
            if version == 1:
                result.update(agentInfo=info, agentCapabilities={"loadSession": True,
                                                                 "sessionCapabilities": capabilities})
            else:
                result.update(info=info, capabilities={"session": capabilities})
        elif method == "session/new":
            refusal = Path("refuse-first-new")
            if refusal.exists():
                refusal.unlink()
                send({"id": request["id"], "error": {"code": -32603, "message": "Refused first session"}})
                continue
            session_count += 1
            ident = f"roots-{session_count}"
            record_json(f"{ident}.json", request["params"])
            result = {"sessionId": ident, "configOptions": config_options}
        elif method == "session/list":
            saved = {"sessionId": "external", "cwd": os.getcwd(), "title": "External workspace"}
            reported = Path("reported-roots.json")
            if reported.exists():
                saved["additionalDirectories"] = json.loads(reported.read_text(encoding="utf-8"))
            result = {"sessions": [saved]}
        elif method in ("session/load", "session/resume"):
            ident = request["params"]["sessionId"]
            record_json(f"load-{ident}.json", request["params"])
            result = {"configOptions": config_options}
            if version == 2:
                send_update(ident, "replay_complete")
                send_update(ident, "state_update", state="idle")
                result["sessionId"] = ident
        elif method == "session/close":
            result = {}
        elif method == "session/prompt":
            record_json("roots-prompt.json", request["params"])
            result = {"stopReason": "end_turn"}
        else:
            raise AssertionError(method)
        send({"id": request["id"], "result": result})


FORM_VALUE = "界 tail " + "z" * 60


def text_input_agent():
    pending = None

    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        if method == "initialize":
            result = {"protocolVersion": 1, "agentCapabilities": {
                "loadSession": True, "sessionCapabilities": {"list": {}}}}
        elif method == "session/new":
            result = {"sessionId": "keybindings-form"}
        elif method == "session/list":
            result = {"sessions": [{"sessionId": "saved", "title": "Saved without directory"}]}
        elif method == "session/load":
            record_json("load.json", request["params"])
            result = {}
        elif method == "session/prompt":
            pending = request["id"]
            send({"id": "edit", "method": "elicitation/create", "params": {
                "sessionId": "keybindings-form", "mode": "form", "message": "Edit existing value",
                "requestedSchema": {"type": "object", "properties": {
                    "value": {"type": "string", "default": FORM_VALUE, "title": "Test value"}}}
            }})
            continue
        elif request["id"] == "edit":
            record_json("answer.json", request["result"])
            send({"id": pending, "result": {"stopReason": "end_turn"}})
            continue
        else:
            raise AssertionError(request)
        send({"id": request["id"], "result": result})


def caret_column(output, columns):
    frame = last_complete_frame(output)
    cursor = re.search(rb"(?:\x1b\[(\d+)D)?\x1b\[\?25h\x1b\[2 q\x1b\[\?2026l$", frame)
    assert cursor, frame
    column = columns - 1 - int(cursor[1] or 0)
    assert 0 <= column < columns, frame
    return column


def test_text_inputs(executable):
    with TemporaryDirectory(prefix="mitten-form-keys-") as directory:
        root = Path(directory).resolve()
        snippets = root / "mitten" / "prompts"
        snippets.mkdir(parents=True)
        (snippets / "edit.md").write_text("Snippet result {{word}}", encoding="utf-8")
        with running_mitten(executable, directory, agent_args=("--text-input-agent",)) as fd:
            def send(keys, marker):
                os.write(fd, keys)
                return get_output(fd, 4, marker)

            send(b"\x1bxXstatus\x01\x04\r", b"keybindings-form")
            send(b"\x07", b"Type a prompt")
            inline_hint = b"Tab"
            assert caret_column(send(b"open form\r", b"Edit existing value"), 108) > 4
            # The frame border and padding, then the field indent and input marker, precede the text.
            assert caret_column(send(b"\x01", inline_hint), 108) == 8
            assert caret_column(send(b"\x06", inline_hint), 108) == 10
            send(b"\x08" + "漢".encode() + b"\x0b\x19\x05", inline_hint)

            set_size(fd, 24, 80)
            resized = get_output(fd, 4, inline_hint)
            assert caret_column(resized, 80) > 4
            assert caret_column(send(b"\x01", inline_hint), 80) == 8
            set_size(fd, 25, 108)
            get_output(fd, 4, inline_hint)
            send(b"\t", highlighted_text(b"> Submit answer"))
            os.write(fd, b"\r")
            wait_for_file(root / "answer.json")
            get_output(fd, 4, READY)
            assert json.loads((root / "answer.json").read_text()) == {
                "action": "accept", "content": {"value": "漢" + FORM_VALUE[1:]},
            }

            (root / "answer.json").unlink()
            send(b"open another form\r", b"Edit existing value")
            send(b"\x03", b"C-c bindings")
            send(b"\x07", b"Edit existing value")
            assert not (root / "answer.json").exists()
            os.write(fd, b"\x07")
            wait_for_file(root / "answer.json")
            get_output(fd, 4, READY)
            assert json.loads((root / "answer.json").read_text()) == {"action": "cancel"}

            send(b"\x1bxsnippet edit\r", b"Insert into prompt")
            send(b"\r", b"Enter keep value")
            send(b"prefix\x15\x19\x01\x1bdfinal\r", b"Insert into prompt")
            send(b"\x1b[B\r", b"Snippet result final")

            send(b"\x03b", b"Saved without directory")
            send(b"\x1b[B\r", b"Enter the directory")
            send(b"\r", b"Enter keep value")
            send(b"X" + os.fsencode(root) + b"\x01\x04\r", b"Insert into prompt")
            send(b"\x1b[B\r", READY)
            wait_for_file(root / "load.json")
            assert json.loads((root / "load.json").read_text())["cwd"] == str(root)


def settings_agent():
    def selector(option_id, name, category, values):
        return {
            "id": option_id,
            "type": "select",
            "name": name,
            "category": category,
            "currentValue": values[0][0],
            "options": [{"value": value, "name": label} for value, label in values],
        }

    policies = [
        selector("policy", "Action policy", "mode", [("a", "Observe"), ("b", "Assist")]),
        selector("other-policy", "Secondary policy", "mode", [("x", "First"), ("y", "Second")]),
    ]
    engine = selector("engine", "Choose an engine", "model", [("m1", "Quartz"), ("m2", "Garnet")])
    effort = selector("reasoning_effort", "Reasoning effort", "thought_level",
                      [("standard", "Standard"), ("deep", "Deep"), ("max", "Maximum")])
    speed = {"id": "fixture-speed", "type": "boolean", "name": "Fast mode", "category": "speed",
             "currentValue": False}
    options = [*policies, engine]
    changes = []
    pending_prompt = None
    pending_permission = False
    cancel_requested = False
    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        if method == "initialize":
            result = {"protocolVersion": 1}
        elif method == "session/new":
            result = {"sessionId": "settings-test", "configOptions": options}
        elif method == "session/list":
            result = {"sessions": []}
        elif method == "session/set_config_option":
            params = request["params"]
            assert params["sessionId"] == "settings-test", params
            option = next(option for option in options if option["id"] == params["configId"])
            assert params.get("type") == ("boolean" if option is speed else None), params
            changes.append([params["configId"], params["value"]])
            Path("changes.json").write_text(json.dumps(changes), encoding="utf-8")
            if option is effort and params["value"] == "max":
                send({"id": request["id"], "error": {"code": -32602, "message": "Maximum effort unavailable"}})
                continue
            option["currentValue"] = params["value"]
            if option is engine:
                options = [engine, effort, speed, *policies] if option["currentValue"] == "m2" else [*policies, engine]
            result = {"configOptions": options}
        elif method == "session/prompt":
            pending_prompt = request["id"]
            if request["params"]["prompt"][0]["text"] == "hold permission":
                pending_permission = True
                send({
                    "id": "permission", "method": "session/request_permission",
                    "params": {
                        "sessionId": "settings-test", "toolCall": {"toolCallId": "tool", "title": "Fixture tool"},
                        "options": [{"optionId": "allow", "name": "Allow once", "kind": "allow_once"}],
                    },
                })
            continue
        elif method == "session/cancel" and pending_prompt is not None:
            if pending_permission:
                cancel_requested = True
                continue
            request["id"] = pending_prompt
            pending_prompt = None
            result = {"stopReason": "cancelled"}
        elif method is None and request["id"] == "permission":
            assert cancel_requested and request["result"]["outcome"]["outcome"] == "cancelled", request
            request["id"] = pending_prompt
            pending_prompt = None
            pending_permission = False
            cancel_requested = False
            result = {"stopReason": "cancelled"}
        else:
            raise AssertionError(method)
        send({"id": request["id"], "result": result})


@contextmanager
def running_mitten(executable, directory, version=1, agent_args=("--agent",), options=(), path=None,
                   first_screen=READY, preset=None):
    agent_command = [preset] if preset else ["--", sys.executable, __file__, *agent_args]
    command = [executable, "--acp-version", str(version), *options, *agent_command]
    env = dict(XDG_STATE_HOME=str(Path(directory, "state")))
    if path is not None:
        env["PATH"] = path
    with mitten_pty(command, cwd=directory, size=(25, 108), **env) as fd:
        if "--resume" not in options:
            begin_session(fd)
        get_output(fd, 4, first_screen)
        yield fd
        os.write(fd, b"\x18\x03")
        get_output(fd, 4, LEAVE_SCREEN)


def test_debug_snapshot(executable):
    with TemporaryDirectory(prefix="mitten-private-cwd-") as directory:
        with running_mitten(executable, directory, options=("--no-prompt-history",)) as fd:
            os.write(fd, b"private prompt text\r")
            get_output(fd, 4, b"Received prompt 1")
            os.write(fd, b"unsent secret\x1bxdebug-info\r")
            output = get_output(fd, 4, b"outgoing RPCs")
            snapshot_frame = next(frame for frame in output.split(b"\0") if b"outgoing RPCs" in frame)
            for text in (b"Debug snapshot", b"Peak RSS", b"Active buffer", b"Active connection", b"ACP v1"):
                assert text in snapshot_frame, snapshot_frame
            for secret in (b"private prompt text", b"unsent secret", b"mitten-private-cwd-"):
                assert secret not in snapshot_frame, snapshot_frame
            os.write(fd, b"\x07")
            get_output(fd, 4, b"unsent secret")


def test_event_trace(executable):
    with TemporaryDirectory(prefix="mitten-trace-private-path-") as directory:
        target = Path(directory, "recent trace.tsv")
        with running_mitten(executable, directory, options=("--no-prompt-history",)) as fd:
            def run_command(command, marker):
                os.write(fd, b"\x1bx" + command + b"\r")
                get_output(fd, 4, marker)

            run_command(b"dump-event-trace empty.tsv", b"Event trace exported")
            empty_path = Path(directory, "empty.tsv")
            wait_for_file(empty_path)
            empty = empty_path.read_text(encoding="utf-8").splitlines()
            assert empty[1] == "enabled\tfalse" and len(empty) == 5, empty

            run_command(b"start-event-trace", b"Event tracing enabled")
            os.write(fd, b"trace-private-prompt\r")
            get_output(fd, 4, RUNNING)
            Path(directory, "release-trace-prompt").touch()
            get_output(fd, 4, b"Received prompt 1")
            run_command(b"stop-event-trace", b"Event tracing stopped")
            run_command(b"dump-event-trace recent trace.tsv", b"Event trace exported")

            wait_for_file(target)
            data = target.read_text(encoding="utf-8")
            for secret in (directory, "trace-private-prompt", "Received prompt 1", "keybindings-test", "jsonrpc"):
                assert secret not in data, data
            assert stat.S_IMODE(target.stat().st_mode) == 0o600
            top, enabled, overwritten, dropped, columns, *entries = data.splitlines()
            assert top == "mitten-event-trace-v1" and enabled == "enabled\tfalse", data
            assert overwritten.startswith("overwritten\t") and dropped.startswith("dropped\t"), data
            assert columns == "sequence\telapsed_us\tevent\tbuffer\tconnection\tvalue\tmethod", data
            events = [entry.split("\t") for entry in entries]
            request, = [e for e in events if e[2] == "rpc-sent" and e[6] == "session/prompt"]
            response, = [e for e in events if e[2] == "rpc-response" and e[6] == "session/prompt"]
            assert request[3:7] == response[3:7] and int(request[0]) < int(response[0]), data
            assert any(e[2] == "snapshot-published" for e in events), data
            assert any(e[2] == "snapshot-applied" for e in events), data

            run_command(b"dump-event-trace recent trace.tsv", b"A file already exists")
            assert target.read_text(encoding="utf-8") == data
            alias = Path(directory, "alias.tsv")
            alias.symlink_to(target.name)
            run_command(b"dump-event-trace alias.tsv", b"A file already exists")
            assert alias.is_symlink() and target.read_text(encoding="utf-8") == data
            assert not list(Path(directory).glob(".mitten-trace-*"))


def test_prefix_hints(executable):
    with TemporaryDirectory(prefix="mitten-prefix-hints-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        (config / "keybindings.yml").write_text(
            'bindings: {"C-x z": status, "C-x l": "", "C-c h": help}\n', encoding="utf-8")
        with running_mitten(executable, directory) as fd:
            terminal = TerminalOutput(fd)

            def wait(marker):
                return terminal.read_through(b"\0", time.monotonic() + 4, after=marker)

            def frame(output):
                return last_complete_frame(output) + b"\0"

            def transcript_rows(output):
                return {row: match[0] for row, line in enumerate(frame(output).split(b"\r\n"))
                        if (match := re.search(rb"scroll-marker-\d+", line))}

            def send(keys, marker):
                os.write(fd, keys)
                return wait(marker)

            send(b"scroll fixture\r", b"scroll-marker-059")
            before = send(b"\x1b[5~kept draft", b"kept draft")
            visible = transcript_rows(before)
            assert visible and b"scroll-marker-059" not in visible.values(), before

            started = time.monotonic()
            os.write(fd, b"\x18")
            terminal.pending.extend(get_output(fd, 0.2))
            assert b"C-x bindings" not in terminal.pending, terminal.pending
            shown = wait(b"C-x bindings")
            assert time.monotonic() - started >= 0.5
            plain = re.sub(SGR, b"", frame(shown))
            assert all(entry in plain for entry in (b"z  status", b"w  copy-reply", b"C-w  copy-code", b"u  tools")), plain
            border = [row for row in frame(shown).split(b"\r\n")
                      if re.search(rb"C-x bindings|z  status|" + "╰".encode(), re.sub(SGR, b"", row))]
            assert len(border) == 3 and all(b"\x1b[7m" not in row for row in border), border
            assert "╭ C-x bindings".encode() in re.sub(SGR, b"", border[0]), border
            assert "│".encode() in border[1] and "╯".encode() in border[2], border
            assert b"l  links" not in plain and b"d  delete-saved-session" not in plain, plain
            assert b"c  session-settings" not in plain and b"b  switch-session" not in plain, plain
            covered = transcript_rows(shown)
            assert covered and covered.items() <= visible.items(), shown
            assert caret_column(shown, 108) == caret_column(before, 108)

            dismissed = send(b"\x07", b"kept draft")
            assert b"C-x bindings" not in frame(dismissed) and transcript_rows(dismissed) == visible, dismissed
            assert caret_column(dismissed, 108) == caret_column(before, 108)

            quick = send(b"\x18z", b"Session status")
            assert b"C-x bindings" not in quick + terminal.pending + get_output(fd, 0.6), quick
            send(b"\x07", b"kept draft")
            os.write(fd, b"\x18\x07")
            assert b"C-x bindings" not in get_output(fd, 0.6)

            shown = send(b"\x03", b"C-c bindings")
            plain = re.sub(SGR, b"", frame(shown))
            assert b"h  help" in plain and b"C-c  cancel" not in plain, plain
            assert all(entry in plain for entry in (b"c  session-settings", b"m  cycle-mode", b"p  select-model")), plain
            assert all(entry in plain for entry in (b"b  switch-session", b"k  close-session", b"n  new-session",
                                                       b"o  new-session-with-options", b"r  rename-session",
                                                       b"u  reopen-session")), plain
            assert "╭ C-c bindings".encode() in plain and "╯".encode() in plain, plain
            dismissed = send(b"\x07m", b"kept draftm")
            assert b"C-c bindings" not in frame(dismissed), dismissed
            send(b"\x7f", b"kept draft")
            send(b"\x03", b"C-c bindings")
            completed = send(b"h", b"Local commands (M-x)")
            assert b"C-c bindings" not in frame(completed), completed
            assert "› kept draft".encode() in re.sub(SGR, b"", frame(completed)), completed
            send(b"\x07", b"kept draft")

            set_size(fd, 24, 80)
            wait(b"kept draft")
            picker = re.sub(SGR, b"", frame(send(b"\x03b", b"Switch session")))
            assert b"Open sessions" in picker and b"Title  " not in picker and "› kept draft".encode() in picker, picker
            restored = send(b"\x07", SHOW_CURSOR)
            assert b"kept draft" in frame(restored) and caret_column(restored, 80) == 12, restored


def test(executable):
    with TemporaryDirectory(prefix="mitten-keybindings-") as directory:
        def send(keys, marker):
            os.write(fd, keys)
            return get_output(fd, 4, marker)

        def submitted(expected):
            prompts = json.loads(Path(directory, "prompts.json").read_text(encoding="utf-8"))
            assert ["".join(part["text"] for part in prompt) for prompt in prompts] == expected

        with running_mitten(executable, directory) as fd:
            send(b"\x1b[Z", b"Transcript details \xc2\xb7 compact")
            send(b"\x1bxcycle-mode\r", b"The agent did not provide a mode selector")
            send(b"\x03p", b"The agent did not provide a model selector")
            send(b"?", b"Local commands (M-x)")
            send(b"\x07", b"Type a prompt")
            send(b"alpha?\nbravo\x1b[13;2ucharlie\x1b[27;2;13~delta\x0fecho", b"echo")
            assert not Path(directory, "prompts.json").exists()
            send(b"\r", b"Received prompt 1")
            first = "alpha?\nbravo\ncharlie\ndelta\necho"
            submitted([first])
            send(b"alpha newest\r", b"Received prompt 2")
            second = "alpha newest"
            send(b"draft\x01\x06", b"draft")
            send(b"\x12alpha", b"Reverse history search")
            send(b"\x12", b"bravo")
            send(b"\x07X\r", b"Received prompt 3")
            third = "dXraft"
            submitted([first, second, third])

            send("\x12alpha界".encode(), b"No match in history search")
            send(b"\x7f", b"Reverse history search")
            send(b"\r", b"alpha newest")
            submitted([first, second, third])
            send(b"\r", b"Received prompt 4")
            submitted([first, second, third, second])

            palette = send(b"\x1bx", b"Local command")
            send(b"help\n", b"help")
            help_view = send(b"\r", b"Local commands (M-x)")
            for output, marker in ((palette, b"Local command"), (help_view, b"Local commands (M-x)")):
                frame = next(part for part in output.split(b"\0") if marker in part)
                plain = re.sub(rb"\x1b\[[0-9;]*m", b"", frame)
                entries = re.findall(rb"(?m)^(?:" + "│ ".encode() + rb")?([a-z][a-z-]*) {2,}\S", plain)
                assert len(entries) >= 4 and entries[0] == b"help", entries
                assert entries[1:] == sorted(entries[1:]), entries
            send(b"\x07", b"Type a prompt")

            send("lost\x15kept\nnaïve foo.bar\x17!\x19\x01\x1bd\x05\na two\x01\x1bd\x05+\x19\r".encode(),
                 b"Received prompt 5")
            fifth = "kept\n foo.!bar\n two+a"
            submitted([first, second, third, second, fifth])

            send(b"scroll fixture\r", b"scroll-marker-059")
            send(b"redraw draft", b"redraw draft")
            before = send(b"\x1b[5~", b"M-> follow new output")
            after = send(b"\x0c", b"M-> follow new output")
            assert b"\x1b[2J\x1b[H" in after, after
            assert b"redraw draft" in after, after

            def markers(output):
                frame = next(part for part in output.split(b"\0") if b"M-> follow new output" in part)
                return re.findall(rb"scroll-marker-\d{3}", frame)

            assert markers(before) and markers(before) == markers(after), (before, after)


def test_transcript_paging(executable):
    for overrides in (None, 'bindings: {"M-p u": transcript-page-up, "M-v": transcript-page-up, "C-v": ""}\n'):
        with TemporaryDirectory(prefix="mitten-transcript-paging-") as directory:
            config = Path(directory, "mitten")
            config.mkdir()
            if overrides:
                (config / "keybindings.yml").write_text(overrides, encoding="utf-8")
            command = [executable, "--", sys.executable, __file__, "--agent"]
            tty = PtyTerminal(command, cwd=directory, size=(24, 80), screen=True,
                              XDG_STATE_HOME=str(Path(directory, "state")))
            try:
                tty.wait_text("Tab scope")
                tty.send(b"\r")
                tty.wait_screen(lambda screen: screen.ready() and screen.contains("Type a prompt") and
                                not screen.contains("Switch session"), "ready prompt")
                tty.send(b"scroll fixture\r")
                tty.wait_text("scroll-marker-059")
                tty.send(b"kept draft\x01\x06")
                bottom = tty.wait_text("kept draft")

                def page(keys, at_bottom):
                    tty.send(keys)
                    return tty.wait_screen(lambda screen: screen.contains("kept draft") and
                                           screen.contains("scroll-marker-059") == at_bottom and
                                           (at_bottom or screen.contains("M-> follow new output")),
                                           "transcript page with the draft intact")

                up = b"\x1bpu" if overrides else b"\x1bp"
                assert page(up, False).cursor == bottom.cursor
                if overrides:
                    tty.send(b"\x16X")
                    tty.wait_screen(lambda screen: screen.contains("kXept draft") and
                                    not screen.contains("scroll-marker-059"), "unbound C-v keeps the viewport")
                    tty.send(b"\x7f")
                    page(b"\x1b>", True)
                    page(b"\x1bv", False)
                else:
                    page(b"\x1bv", True)
                    page(up, False)
                    page(b"\x16", True)
                page(b"\x1b>", True)
                tty.send(b"\x13scroll-marker-05")
                search = tty.wait_text("Forward transcript search · scroll-marker-05")
                tty.send(up)
                tty.wait_screen(lambda screen: not screen.contains("scroll-marker-059") and
                                screen.contains("Forward transcript search · scroll-marker-05"),
                                "paging while keeping the transcript search", after=search)
                tty.send(b"\x07")
                tty.wait_screen(lambda screen: screen.contains("scroll-marker-059") and screen.contains("kept draft")
                                and not screen.contains("transcript search"), "cancelled search restores viewport")
                tty.send(b"\x1bxbuild-info\r")
                info = tty.wait_screen(lambda screen: screen.contains("Build info") and
                                       screen.contains("scroll-marker-059"), "build information under the transcript")
                tty.send(up)
                tty.wait_screen(lambda screen: screen.contains("Build info") and
                                not screen.contains("scroll-marker-059"), "transcript pages above build information",
                                after=info)
                tty.send(b"\x07")
                tty.send(b"\x18\x03")
                assert tty.wait_exit() == 0
            finally:
                tty.cleanup()


def test_persistent_prompt_history(executable):
    with TemporaryDirectory(prefix="mitten-prompt-history-") as directory:
        state = Path(directory, "state", "mitten")
        archive = state / "prompt-history.json"
        with running_mitten(executable, directory) as fd:
            os.write(fd, b"previous\n launch\r")
            get_output(fd, 4, b"Received prompt 1")
        assert json.loads(archive.read_text(encoding="utf-8")) == ["previous\n launch"]
        assert state.stat().st_mode & 0o777 == 0o700
        assert archive.stat().st_mode & 0o777 == 0o600
        assert (state / "prompt-history.lock").stat().st_mode & 0o777 == 0o600

        with running_mitten(executable, directory, options=("--no-prompt-history",)) as fd:
            os.write(fd, b"\x12")
            get_output(fd, 4, b"No sent prompts to search")
            os.write(fd, b"sensitive prompt\r")
            get_output(fd, 4, b"Received prompt 1")
        assert json.loads(archive.read_text(encoding="utf-8")) == ["previous\n launch"]

        with running_mitten(executable, directory) as fd:
            os.write(fd, b"unsent draft\x12previous")
            get_output(fd, 4, b"Reverse history search")
            os.write(fd, b"\x07")
            get_output(fd, 4, b"unsent draft")
            os.write(fd, b"\x1bxclear-prompt-history\r")
            get_output(fd, 4, b"Prompt history cleared")
            os.write(fd, b"\x12")
            get_output(fd, 4, b"No sent prompts to search")
        assert not archive.exists()

        with (state / "prompt-history.lock").open("r+b") as lock, running_mitten(executable, directory) as fd:
            fcntl.flock(lock, fcntl.LOCK_EX)
            try:
                os.write(fd, b"unsent under contention\x12previous")
                get_output(fd, 1, b"Loading prompt history")
                os.write(fd, b"\x0c")
                get_output(fd, 1, b"\x1b[2J\x1b[H")
                os.write(fd, b"\x07\x15queued before clear\r")
                get_output(fd, 1, b"Received prompt 1")
                os.write(fd, b"\x1bxclear-prompt-history\r")
                get_output(fd, 1, b"Clearing prompt history")
                os.write(fd, b"queued after clear\r")
                get_output(fd, 1, b"Received prompt 2")
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            get_output(fd, 4, b"Prompt history cleared")
        assert json.loads(archive.read_text(encoding="utf-8")) == ["queued after clear"]

        archive.chmod(0o640)
        with running_mitten(executable, directory) as fd:
            os.write(fd, b"draft survives\x12")
            get_output(fd, 4, b"History requires an owner-only directory")
            os.write(fd, b" failure")
            get_output(fd, 4, b"draft survives failure")


def test_attachment(executable):
    # Attachment input and prompt preparation are shared by both ACP versions. This runs on v2; the AcpV1 and AcpV2
    # tests cover each version's image capability and the serialization of resource links and images.
    version = 2
    with TemporaryDirectory(prefix="mitten-attachment-keys-") as directory:
        Path(directory, "project archive").mkdir()
        folder = Path(directory, "project notes")
        folder.mkdir()
        (folder / "notes first.txt").write_text("other attachment", encoding="utf-8")
        fixture = folder / "notes with spaces.txt"
        fixture.write_text("attachment", encoding="utf-8")
        edited = folder / "review.png"
        edited.touch()
        image = folder / "preview.png"
        image_data = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jX1sAAAAASUVORK5CYII="
        image.write_bytes(b64decode(image_data))
        with running_mitten(executable, directory, version, ("--agent", str(version))) as fd:
            def send(keys, marker):
                os.write(fd, keys)
                return get_output(fd, 4, marker)

            send(b"@", b"@ File path")
            send(b"@literal user@example.test ", b"user@example.test")
            send(b"@", b"@ File path")
            send(b"missing.txt", b"Enter open or insert")
            output = send(b"\r", b"Could not find a file or directory")
            assert b"@ File path" in output, output
            send(b"\x1b", b"@literal user@example.test")

            send(b"Use  as a reference", b"as a reference")
            os.write(fd, b"\x01" + b"\x06" * len("@literal user@example.test Use "))
            send(b"@Xpro\x01\x04", b"project archive/")
            output = send(b"\x1b[B\r", b"project notes/notes with spaces.txt")
            assert b"@ File path" in output and b'@"project notes/"' not in output, output
            send(b'notes', b'project notes/notes with spaces.txt')
            send(b'\x1b[B\r', b'@"project notes/notes with spaces.txt"')

            send(b"\x05 and modify @project notes/preview.png\r", b'@"project notes/preview.png"')
            os.write(fd, b"\x02" * len('preview.png"') + b"\x04")
            # Replace the original image path with a different file of the same role.
            os.write(fd, b"\x04" * len("review") + b"review\x05")
            send(b" under @project notes/\r", b'@"project notes/"')

            send(b" @project notes/preview.png\r", b'@"project notes/preview.png"')
            os.write(fd, b"\x7f" * len(' @"project notes/preview.png"'))
            send(b"\x1bxattach project notes/preview.png\r", b"1 attached")
            send(b"\x1bxattachments\r", b"Image  project notes/preview.png")
            send(b"\x07", b"1 attached")
            send(b"\r", b"Received prompt 1")

        prompts = json.loads(Path(directory, "prompts.json").read_text(encoding="utf-8"))
        prompt, = prompts
        assert prompt == [
            {"type": "text", "text": '@literal user@example.test Use @"project notes/notes with spaces.txt"'},
            {"type": "resource_link", "uri": fixture.resolve().as_uri(), "name": fixture.name},
            {"type": "text", "text": ' as a reference and modify @"project notes/review.png"'},
            {"type": "resource_link", "uri": edited.resolve().as_uri(), "name": edited.name},
            {"type": "text", "text": ' under @"project notes/"'},
            {"type": "resource_link", "uri": folder.resolve().as_uri() + "/", "name": folder.name},
            {"type": "image", "mimeType": "image/png", "data": image_data, "uri": image.resolve().as_uri()},
        ], prompt


def test_workspace_file_search(executable):
    with TemporaryDirectory(prefix="mitten-workspace-search-") as directory:
        workspace = Path(directory)
        subprocess.run(["git", "init", "-q"], cwd=workspace, check=True)
        (workspace / ".gitignore").write_text("ignored/\n*.cache\n", encoding="utf-8")
        for index in range(40):
            folder = workspace / f"folder-{index}"
            folder.mkdir()
            for number in range(100):
                (folder / f"unrelated-{number}.txt").touch()
        target = workspace / "folder-39" / "unique_workspace_marker.txt"
        target.touch()
        (workspace / "unique_workspace_marker.cache").touch()
        ignored = workspace / "ignored"
        ignored.mkdir()
        (ignored / "unwmar.txt").touch()
        (target.parent / ".gitignore").write_text("nested-unwmar*\n", encoding="utf-8")
        (target.parent / "nested-unwmar.txt").touch()
        commands = workspace / ".test-bin"
        commands.mkdir()
        wrapper = commands / "git"
        (workspace / ".git/large-listing.py").write_text(
            'import sys\nfor index in range(30000):\n'
            '    sys.stdout.buffer.write(f"synthetic-{index:05}-".encode() + b"x" * 200 + b"\\0")\n',
            encoding="utf-8",
        )
        wrapper.write_text(f"""#!/bin/sh
if [ "$1" = ls-files ]; then
    echo $$ >> .git/listings
    if [ -f .git/cancel-listing ]; then
        rm .git/cancel-listing
        echo $$ > .git/canceled-pid
        exec sleep 12
    fi
    if [ -f .git/use-large-listing ]; then
        exec {shlex.quote(sys.executable)} .git/large-listing.py
    fi
fi
if [ "$1" = ls-files ] && [ -f .git/pause-listing ]; then
    touch .git/listing-started
    i=0
    while [ ! -f .git/release-listing ] && [ "$i" -lt 100 ]; do
        sleep 0.05
        i=$((i + 1))
    done
fi
exec {shlex.quote(shutil.which("git"))} "$@"
""", encoding="utf-8")
        wrapper.chmod(0o700)

        with running_mitten(executable, directory, path=str(commands) + os.pathsep + os.environ["PATH"]) as fd:
            os.write(fd, b"@unwmar")
            output = get_output(fd, 4, b"folder-39/unique_workspace_marker.txt")
            frame = next(frame for frame in output.split(b"\0") if b"folder-39/unique_workspace_marker.txt" in frame)
            for excluded in (b"ignored/unwmar.txt", b".cache", b"nested-unwmar"):
                assert excluded not in frame, frame
            os.write(fd, b"\r")
            get_output(fd, 4, b'@"folder-39/unique_workspace_marker.txt"')
            (workspace / ".git/pause-listing").touch()
            os.write(fd, b" @unwmar\t\r\x0c")
            wait_for_file(workspace / ".git/listing-started")
            get_output(fd, 4, b"\x1b[2J\x1b[H")
            (workspace / ".git/release-listing").touch()
            get_output(fd, 4, b'@"folder-39/unique_workspace_marker.txt" @"folder-39/unique_workspace_marker.txt"')
            os.write(fd, b" @./ignored/unw")
            get_output(fd, 4, b"./ignored/unwmar.txt")
            os.write(fd, b"\r")
            get_output(fd, 4, b'@"./ignored/unwmar.txt"')
            os.write(fd, b"\r")
            get_output(fd, 4, b"Received prompt 1")

            listing_log = workspace / ".git/listings"
            calls_before = len(listing_log.read_text().splitlines())
            (workspace / "reopened-search-marker.txt").touch()
            (workspace / ".git/cancel-listing").touch()
            os.write(fd, b"@")
            canceled_pid = workspace / ".git/canceled-pid"
            wait_for_file(canceled_pid)
            os.write(fd, b"\x07@reopmar")
            get_output(fd, 1.5, b"reopened-search-marker.txt")
            assert len(listing_log.read_text().splitlines()) == calls_before + 2, listing_log.read_text()

            (workspace / ".git/use-large-listing").touch()
            os.write(fd, b"\x07@synthetic")
            get_output(fd, 4, b"File index limit reached")
            (ignored / "explicit-after-limit.txt").touch()
            os.write(fd, b"\x07@./ignored/explicit")
            get_output(fd, 4, b"./ignored/explicit-after-limit.txt")

            canceled_pid.unlink()
            (workspace / ".git/cancel-listing").touch()
            os.write(fd, b"\x07@")
            wait_for_file(canceled_pid)
            quitting = time.monotonic()

        assert time.monotonic() - quitting < 2

        prompt, = json.loads((workspace / "prompts.json").read_text(encoding="utf-8"))
        assert [block["uri"] for block in prompt if block["type"] == "resource_link"] == [
            target.resolve().as_uri(), target.resolve().as_uri(), (ignored / "unwmar.txt").resolve().as_uri(),
        ], prompt


def test_workspace_roots(executable):
    with TemporaryDirectory(prefix="mitten-roots-", dir="/tmp") as directory:
        base = Path(directory).resolve()
        workspace, first, second = (base / name for name in ("primary", "first", "second root"))
        for root in (workspace, first, second):
            root.mkdir()
        for root in (first, second):
            (root / "duplicate-marker.txt").touch()
        (first / "only-in-first.txt").touch()
        (second / "only-in-second.txt").touch()
        (base / "alias").symlink_to(first)

        def read(name):
            path = workspace / name
            terminal.wait_for_file(path)
            return json.loads(path.read_text(encoding="utf-8"))

        def wait_for_frame(marker):
            return terminal.read_through(b"\0", time.monotonic() + 4, after=marker)

        def show_external(picker):
            title = b"Saved sessions" if picker == b"\x03b" else b"Sessions"
            os.write(fd, picker)
            frame = last_complete_frame(wait_for_frame(b"External workspace"))
            if title not in frame:
                frame = last_complete_frame(wait_for_frame(b"External workspace"))
            assert title in frame, frame

        options = ("--add-dir", "../first", "--add-dir", "../second root", "--add-dir", "../alias", "--add-dir", ".")
        # A failed first creation keeps the startup roots for the retry. The later new-session call checks that
        # the first successful creation consumes them.
        (workspace / "refuse-first-new").touch()
        with running_mitten(executable, workspace, agent_args=("--workspace-roots-agent",), options=options,
                            first_screen=b"Could not open the session") as fd:
            terminal = TerminalOutput(fd)
            # The switcher returns with New session selected and accepts it once the saved sessions load.
            get_output(fd, 4, b"External workspace")
            os.write(fd, b"\r")
            assert read("roots-1.json") == {
                "cwd": str(workspace), "mcpServers": [], "additionalDirectories": [str(first), str(second)]}
            # The request alone does not prove that the session accepts @ mentions.
            wait_idle_empty_draft(terminal)
            os.write(fd, b"@duplicate")
            first_file, second_file = (root / "duplicate-marker.txt" for root in (first, second))
            output = wait_for_frame(str(second_file).encode())
            assert str(first_file).encode() in output, output[-2500:]
            os.write(fd, b"\x0e\r\r")
            assert read("roots-prompt.json")["prompt"] == [
                {"type": "text", "text": f'@"{second_file}"'},
                {"type": "resource_link", "uri": second_file.as_uri(), "name": second_file.name}]

            os.write(fd, b"\x1bxnew-session-with-options\r")
            wait_for_frame(b"Session options for new session")
            # The working directory comes first, then the system prompt and the additional directories.
            os.write(fd, b"\x0e\x0e\r../first\r\x0e\r../second root\r\x0e\x0e\r")
            assert read("roots-2.json")["additionalDirectories"] == [str(first), str(second)]
            # Every buffer here has the same directory. A draft marks the current one, so an idle header above an
            # empty draft identifies the next session once it accepts prompts, rather than its setup screen.
            os.write(fd, b"roots-2 draft")
            wait_for_frame(b"roots-2 draft")
            os.write(fd, b"\x1bxnew-session\r")
            assert read("roots-3.json")["additionalDirectories"] == []
            wait_idle_empty_draft(terminal)
            os.write(fd, b"@only-in-first\r")
            wait_for_frame(b"Could not find a file or directory at only-in-first")
            os.write(fd, b"\x07\x03b")
            wait_for_frame(b"Open sessions")
            os.write(fd, b"\x1b[A\r")
            wait_for_frame(b"roots-2 draft")
            os.write(fd, b"\x15@only-in-first")
            wait_for_frame(b"only-in-first.txt")
            os.write(fd, b"\x07\x1bxrestart-agent\r")
            assert read("load-roots-2.json")["additionalDirectories"] == [str(first), str(second)]

        with running_mitten(executable, workspace, agent_args=("--workspace-roots-agent",),
                            options=("--resume", "external"), first_screen=b"Review additional workspace roots") as fd:
            terminal = TerminalOutput(fd)
            assert not (workspace / "load-external.json").exists()
            os.write(fd, b"\x0e\r")
            assert read("load-external.json")["additionalDirectories"] == []
            wait_for_frame(READY)

        (workspace / "load-external.json").unlink()
        with running_mitten(executable, workspace, agent_args=("--workspace-roots-agent",),
                            options=("--clear-add-dirs",)) as fd:
            terminal = TerminalOutput(fd)
            show_external(b"\x03b")
            os.write(fd, b"\x13external\r")
            assert read("load-external.json")["additionalDirectories"] == []
            output = wait_for_frame(READY)
            assert b"Review additional workspace roots" not in output, output

        (workspace / "reported-roots.json").write_text(json.dumps([str(first)]), encoding="utf-8")
        (workspace / "load-external.json").unlink()
        with running_mitten(executable, workspace, agent_args=("--workspace-roots-agent",),
                            options=("--clear-add-dirs",)) as fd:
            terminal = TerminalOutput(fd)
            show_external(b"\x03b")
            os.write(fd, b"\x13external\r")
            assert read("load-external.json")["additionalDirectories"] == [str(first)]

        for picker, select, edit in ((b"\x03b", b"\x1b[B", b"\x1b[13;2u"),
                                     (b"\x03b", b"\x13external", b"\x1b[27;2;13~"),
                                     (b"\x03b", b"\x1b[B", b"e")):
            (workspace / "load-external.json").unlink()
            with running_mitten(executable, workspace, agent_args=("--workspace-roots-agent",),
                                options=("--clear-add-dirs",)) as fd:
                terminal = TerminalOutput(fd)
                show_external(picker)
                os.write(fd, select + edit)
                frame = wait_for_frame(b"Session options for reopening")
                assert str(first).encode() in frame, frame[-2500:]
                assert not (workspace / "load-external.json").exists()
                os.write(fd, b"\x0e\x1b[3~\x0e\r../second root\r\x0e\x0e\r")
                assert read("load-external.json")["additionalDirectories"] == [str(second)]


def test_system_prompts(executable, version):
    with TemporaryDirectory(prefix="mitten-system-", dir="/tmp") as directory:
        root = Path(directory).resolve()
        config = root / "mitten"
        snippets = config / "prompts"
        snippets.mkdir(parents=True)
        (config / "config.json").write_text(json.dumps({"agents": {"demo": {
            "command": sys.executable, "args": [__file__, "--workspace-roots-agent", str(version)],
            "system_prompt_snippet": "default"}}}), encoding="utf-8")
        default = snippets / "default.md"
        default_text = "Use {{_agent_name}} via {{_preset_name}} in {{_cwd}}."
        default.write_text(default_text, encoding="utf-8")
        (snippets / "custom.md").write_text("Review {{topic}} in {{_cwd}}.", encoding="utf-8")
        (snippets / "settings.md").write_text("Settings {{_model_name}} at {{_thought_level}}", encoding="utf-8")
        (root / "reported-roots.json").write_text("[]", encoding="utf-8")

        def expect_prompt(path, expected):
            terminal.wait_for_file(root / path)
            params = json.loads((root / path).read_text(encoding="utf-8"))
            if expected is None:
                assert "systemPrompt" not in params, params
            else:
                assert params["systemPrompt"] == {"mode": "append", "content": [{"type": "text", "text": expected}]}, params
            if version == 2 and path.startswith("load-"):
                assert params["replayFrom"] == {"type": "start"}, params

        log = root / "protocol.jsonl"
        options = ("--protocol-log", str(log))

        def open_requests():
            return [entry["message"] for entry in map(json.loads, log.read_text(encoding="utf-8").splitlines())
                    if entry["direction"] == "send" and entry["message"].get("method") in
                    ("session/new", "session/load", "session/resume")]

        def send(keys, marker):
            os.write(terminal.fd, keys)
            return last_complete_frame(terminal.read_through(b"\0", time.monotonic() + 4, after=marker))

        with running_mitten(executable, str(root), version, options=options, preset="demo") as fd:
            terminal = TerminalOutput(fd)

            automatic = f"Use workspace-fixture via demo in {root}."
            expect_prompt("roots-1.json", automatic)
            send(b"\x1bxsnippet settings\r", b"Settings Quartz at Standard")
            # Every session here shares one directory. A draft marks each invoking buffer, so an idle header above an
            # empty draft identifies the new session once setup completes, as the restart below requires.
            send(b"\x07roots-1 draft", b"roots-1 draft")
            os.write(terminal.fd, b"\x03n\r")
            expect_prompt("roots-2.json", automatic)
            wait_idle_empty_draft(terminal)

            send(b"roots-2 draft", b"roots-2 draft")
            send(b"\x03o\r", b"Session options for new session")
            assert not (root / "roots-3.json").exists()
            send(b"\x0e\r\x0e\r", b"Send no system prompt")
            os.write(terminal.fd, b"\x0e\x0e\r")
            expect_prompt("roots-3.json", None)
            wait_idle_empty_draft(terminal)
            send(b"\x1bxrestart-agent\r", READY)
            expect_prompt("load-roots-3.json", None)
            send(b"return-to-roots-3", b"return-to-roots-3")

            send(b"\x03b", b"External workspace")
            frame = send(b"\x13external\r", READY)
            assert b"Session options for reopening" not in frame, frame
            expect_prompt("load-external.json", automatic)
            send(b"\x1bxclose-session\r", b"return-to-roots-3")
            (root / "load-external.json").unlink()

            send(b"\x03b", b"External workspace")
            send(b"\x13external\x1b[13;2u", b"Session options for reopening")
            assert not (root / "load-external.json").exists()
            send(b"\r\x0e\x0e\r", b"topic (required)")
            send(b"\x0e\x0e\x0e\r", b"Complete the required field topic")
            assert not (root / "load-external.json").exists()
            send(b"\x10\x10\r", b"Enter a value")
            send(b"changes\r", b"topic (required)")
            send(b"\x0e\x0e\r", READY)
            expect_prompt("load-external.json", f"Review changes in {root}.")
            send(b"\x1bxclose-session\r", b"return-to-roots-3")
            (root / "load-external.json").unlink()

            send(b"\x1bxswitch-session-with-options\r", b"External workspace")
            send(b"\x13external\r", b"Session options for reopening")
            send(b"\x0e\x0e\r", READY)
            expect_prompt("load-external.json", automatic)

            before_failures = open_requests()
            for text, error in (("{{_model_name}}", b"Built-in placeholder _model_name is unavailable"),
                                ("{{topic}}", b"Complete the required field topic"),
                                (None, b"Prompt snippet 'default' was not found")):
                if text is None:
                    default.unlink()
                else:
                    default.write_text(text, encoding="utf-8")
                frame = send(b"\x1bxnew-session\r", error)
                assert b"Session options for new session" not in frame, frame
                assert open_requests() == before_failures

        (root / "load-external.json").unlink()
        with running_mitten(executable, str(root), version, options=options, preset="demo",
                            first_screen=b"Prompt snippet 'default' was not found") as fd:
            terminal = TerminalOutput(fd)
            send(b"\x1bxswitch-session-with-options\r", b"External workspace")
            send(b"\x13external\r", b"Session options for reopening")
            send(b"\r\x0e\r", b"Send no system prompt")
            send(b"\x0e\x0e\r", READY)
            expect_prompt("load-external.json", None)


def test_settings(executable):
    # The settings flow is shared by both ACP versions. The v2 option identifiers and the "type" field of
    # session/set_config_option are wire behavior, covered by the AcpV2 option tests.
    with TemporaryDirectory(prefix="mitten-settings-keys-") as directory:
        config_dir = Path(directory, "mitten")
        config_dir.mkdir()
        (config_dir / "keybindings.yml").write_text('bindings: {"Shift-Tab": cycle-mode}\n', encoding="utf-8")
        command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--settings-agent"]
        tty = PtyTerminal(command, cwd=directory, size=(25, 108), screen=True,
                          XDG_STATE_HOME=str(Path(directory, "state")))
        try:
            def send(keys, marker):
                tty.send(keys)
                return tty.wait_bytes(marker)

            def focused(keys, text):
                tty.send(keys)
                return tty.wait_screen(lambda screen: screen.highlighted(text), f"focused {text}")

            def current_choice(keys, value):
                tty.send(keys)
                return tty.wait_screen(lambda screen: screen.contains(f"(*) {value}") and screen.highlighted(value),
                                       f"focused current choice {value}")

            def reviewed(keys, label, value):
                tty.send(keys)
                return tty.wait_screen(lambda screen: screen.contains(f"> {label}") and screen.highlighted(value),
                                       f"{label} set to {value}")

            def close_settings():
                tty.send(b"\x07")
                tty.wait_screen(lambda screen: screen.contains("saved draft") and not screen.contains("Session settings"),
                                "return to the draft")

            tty.wait_text("Tab scope")
            send(b"\r", READY)

            send(b"hold request\r", RUNNING)
            busy = b"Wait until the agent is ready to change settings"
            for key in (b"c", b"m", b"p"):
                send(b"\x03" + key, busy)
            assert not Path(directory, "changes.json").exists()
            send(b"\x07", RUNNING)
            send(b"\x03\x03", READY)

            send(b"hold permission\r", b"Permission request")
            send(b"\x1b[B\x07\r", b"Permission request")
            tty.send(b"\x03")
            hint = tty.wait_text("C-c bindings").text()
            assert "C-c  cancel" in hint, hint
            assert all(entry not in hint for entry in ("session-settings", "cycle-mode", "select-model")), hint
            send(b"\x1b", b"Permission request")
            send(b"\x03\x03", READY)

            send(b"saved draft", b"saved draft")
            send(b"\x03m", b"Assist")
            send(b"\x1b[9;2u", b"Observe")
            model = current_choice(b"\x03p", "Quartz")
            tty.send(b"\x1b[Z")
            tty.wait_screen(lambda screen: screen.highlighted("Quartz"), "model picker after Shift-Tab", after=model)
            close_settings()
            focused(b"\x03c", "[ Done ]")
            current_choice(b"\x1b[A\r", "Quartz")
            reviewed(b"\x1b[B\r", "Choose an engine", "Garnet")
            current_choice(b"\x1b[B\r", "Standard")
            send(b"\x1b[B\x1b[B\r", b"setting failed")
            current_choice(b"\r", "Standard")
            reviewed(b"\x1b[B\r", "Reasoning effort", "Deep")
            current_choice(b"\x1b[B\r", "Off")
            reviewed(b"\x1b[A\r", "Fast mode", "On")
            current_choice(b"\r", "On")
            reviewed(b"\x1b", "Fast mode", "On")
            close_settings()

            current_choice(b"\x03p", "Garnet")
            frame = reviewed(b"\x1b[A\r", "Choose an engine", "Quartz")
            assert not frame.contains("Fast mode") and not frame.contains("Reasoning effort"), frame.text()
            current_choice(b"\r", "Quartz")
            reviewed(b"\r", "Choose an engine", "Quartz")
            close_settings()
            assert json.loads(Path(directory, "changes.json").read_text(encoding="utf-8")) == [
                ["policy", "b"], ["policy", "a"], ["engine", "m2"], ["reasoning_effort", "max"],
                ["reasoning_effort", "deep"], ["fixture-speed", True], ["engine", "m1"],
            ]
            send(b"\x18\x03", LEAVE_SCREEN)
            assert tty.wait_exit() == 0
        finally:
            tty.cleanup()


PROMPT_FILE_TEXT = "Fix issue 91\n\n  - keep indentation\nnaïve 日本語\n"


def test_prompt_file(executable):
    def mitten_command(*options):
        return [executable, "--acp-version", "1", *options, "--", sys.executable, __file__, "--prompt-file-agent"]

    def prompts(directory):
        path = Path(directory, "prompts.json")
        return json.loads(path.read_text(encoding="utf-8")) if path.exists() else []

    def quit_mitten(fd):
        os.write(fd, b"\x18\x03")
        get_output(fd, 4, LEAVE_SCREEN)

    def send_when_ready(fd, marker, timeout=6):
        # Enter is ignored until the session accepts prompts, and the draft stays in place.
        deadline = time.monotonic() + timeout
        output = bytearray()
        while marker not in output:
            assert time.monotonic() < deadline, output[-3000:]
            os.write(fd, b"\r")
            output.extend(get_output(fd, 0.3))

    # Process substitution with deferred readiness: the prompt is the startup draft, is read-only until the new
    # session is ready, is sent exactly once, and is recorded in prompt history like a typed prompt.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        Path(directory, "hold-session").touch()
        command = ["/bin/bash", "-c", 'exec "$0" --prompt-file <(printf %s "$MITTEN_TEST_PROMPT") "$@"',
                   executable, "--acp-version", "1", "--", sys.executable, __file__, "--prompt-file-agent"]
        with mitten_pty(command, cwd=directory, size=(25, 108), MITTEN_TEST_PROMPT=PROMPT_FILE_TEXT,
                        XDG_STATE_HOME=str(Path(directory, "state"))) as fd:
            wait_for_file(Path(directory, "agent-started"))
            get_output(fd, 4, b"keep indentation")
            # Typing, a newline, kill, history search, the external editor, and Enter are all refused.
            os.write(fd, b"typed\n\x15\x0b\x12\x18\x05\r")
            get_output(fd, 4, b"The initial prompt is sent when the session is ready")
            # Readiness during the discard confirmation waits for the decision. Keeping the buffer resumes it.
            os.write(fd, b"\x03k")
            get_output(fd, 4, b"Discard unsent draft and attachments and close this session?")
            Path(directory, "release-session").touch()
            get_output(fd, 1)
            assert prompts(directory) == []
            os.write(fd, b"n")
            get_output(fd, 4, b"Received prompt 1")
            assert prompts(directory) == [["fresh", PROMPT_FILE_TEXT]]
            os.write(fd, b"after ready\r")
            get_output(fd, 4, b"Received prompt 2")
            assert prompts(directory) == [["fresh", PROMPT_FILE_TEXT], ["fresh", "after ready"]]
            quit_mitten(fd)
        archive = Path(directory, "state", "mitten", "prompt-history.json")
        assert json.loads(archive.read_text(encoding="utf-8")) == [PROMPT_FILE_TEXT, "after ready"]

    # Confirming the discard after readiness closes the buffer without sending the initial prompt.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        Path(directory, "hold-session").touch()
        prompt_file = Path(directory, "prompt.txt")
        prompt_file.write_text(PROMPT_FILE_TEXT, encoding="utf-8")
        command = mitten_command("--no-prompt-history", "--prompt-file", str(prompt_file))
        with mitten_pty(command, cwd=directory, size=(25, 108)) as fd:
            wait_for_file(Path(directory, "agent-started"))
            get_output(fd, 4, b"keep indentation")
            os.write(fd, b"\x03k")
            get_output(fd, 4, b"Discard unsent draft and attachments and close this session?")
            Path(directory, "release-session").touch()
            get_output(fd, 1)
            os.write(fd, b"y")
            output = get_output(fd, 1)
            assert b"keep indentation" not in last_complete_frame(output), output[-3000:]
            assert prompts(directory) == []
            quit_mitten(fd)

    # A resumed session receives the prompt once, and reconnecting the session does not send it again.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        prompt_file = Path(directory, "prompt.txt")
        prompt_file.write_text(PROMPT_FILE_TEXT, encoding="utf-8")
        command = mitten_command("--no-prompt-history", "--resume", "saved", "--prompt-file", str(prompt_file))
        with mitten_pty(command, cwd=directory, size=(25, 108)) as fd:
            get_output(fd, 4, b"Received prompt 1")
            assert prompts(directory) == [["saved", PROMPT_FILE_TEXT]]
            os.write(fd, b"\x1bxrestart-agent\r")
            os.write(fd, b"after restart")
            send_when_ready(fd, b"Received prompt 2")
            assert prompts(directory) == [["saved", PROMPT_FILE_TEXT], ["saved", "after restart"]]
            quit_mitten(fd)

    # A failed resume keeps the unsent prompt in that buffer's input for explicit recovery in the same session.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        prompt_file = Path(directory, "prompt.txt")
        prompt_file.write_text(PROMPT_FILE_TEXT, encoding="utf-8")
        command = mitten_command("--no-prompt-history", "--resume", "missing", "--prompt-file", str(prompt_file))
        with mitten_pty(command, cwd=directory, size=(25, 108)) as fd:
            output = get_output(fd, 4, b"The initial prompt was not sent")
            assert b"Fix issue 91" in output, output[-3000:]
            assert prompts(directory) == []
            os.write(fd, b"\x03u")
            send_when_ready(fd, b"Received prompt 1")
            assert prompts(directory) == [["missing", PROMPT_FILE_TEXT]]
            quit_mitten(fd)

    # Empty input starts normally without sending anything.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        prompt_file = Path(directory, "empty.txt")
        prompt_file.write_text(" \n\t\n", encoding="utf-8")
        command = mitten_command("--no-prompt-history", "--prompt-file", str(prompt_file))
        with mitten_pty(command, cwd=directory, size=(25, 108)) as fd:
            get_output(fd, 4, READY)
            os.write(fd, b"\x0c")
            begin_session(fd)
            get_output(fd, 0.5)
            assert prompts(directory) == []
            os.write(fd, b"manual\r")
            get_output(fd, 4, b"Received prompt 1")
            assert prompts(directory) == [["fresh", "manual"]]
            quit_mitten(fd)

    # An unreadable path exits before the agent starts or the screen changes.
    with TemporaryDirectory(prefix="mitten-prompt-file-") as directory:
        command = mitten_command("--prompt-file", str(Path(directory, "missing.txt")))
        child, fd = spawn_mitten(command, cwd=directory, size=(25, 108))
        try:
            output = bytearray()
            deadline = time.monotonic() + 4
            while data := read_output(fd, deadline):
                output.extend(data)
            _, status = os.waitpid(child, 0)
        finally:
            os.close(fd)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 1, status
        assert b"Could not read the prompt file" in output and b"missing.txt" in output, output
        assert b"\x1b[?1049h" not in output, output
        assert not Path(directory, "agent-started").exists()


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    elif sys.argv[1] == "--text-input-agent":
        text_input_agent()
    elif sys.argv[1] == "--prompt-file-agent":
        prompt_file_agent()
    elif sys.argv[1] == "--workspace-roots-agent":
        workspace_roots_agent(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    elif len(sys.argv) > 2 and sys.argv[2] == "--text-inputs":
        test_text_inputs(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--debug-snapshot":
        test_debug_snapshot(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--event-trace":
        test_event_trace(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--prefix-hints":
        test_prefix_hints(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--transcript-paging":
        test_transcript_paging(sys.argv[1])
    elif sys.argv[1] == "--settings-agent":
        settings_agent()
    elif len(sys.argv) > 2 and sys.argv[2] == "--attachment":
        test_attachment(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--file-search":
        test_workspace_file_search(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--workspace-roots":
        test_workspace_roots(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--system-prompts":
        test_system_prompts(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "--prompt-file":
        test_prompt_file(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--prompt-history":
        test_persistent_prompt_history(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "--settings":
        test_settings(sys.argv[1])
    else:
        test(sys.argv[1])
