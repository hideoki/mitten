import errno
import json
import os
from pathlib import Path
import re
import select
import signal
import sys
from tempfile import TemporaryDirectory
import threading
import time

sys.dont_write_bytecode = True
from acp_mock import send, send_update
from pty_support import (ANSI_CSI, LEAVE_SCREEN, READY, SGR, SHOW_CURSOR, SYNC_END, find_marker_end, highlighted_text,
                         last_complete_frame, set_size, spawn_mitten)


FIRST = "first"
SECOND = "second folder"
SAVED = "saved folder"
TEST_PATH = str(Path(__file__).resolve())
QUIT_WARNING = b"Quit Mitten and interrupt unfinished work in"


def record(root, entry):
    data = json.dumps({"pid": os.getpid(), **entry}).encode() + b"\n"
    descriptor = os.open(root / "events.jsonl", os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
    try:
        os.write(descriptor, data)
    finally:
        os.close(descriptor)


def records(root):
    log = root / "events.jsonl"
    return [json.loads(line) for line in log.read_text().splitlines() if line] if log.exists() else []


def initializations(events):
    return [(event["pid"], index) for index, event in enumerate(events) if event.get("method") == "initialize"]


def switcher_listing(events):
    """Return the first switcher session/list, which has empty parameters, recorded after the last session/close."""
    closed = max((index for index, event in enumerate(events) if event.get("method") == "session/close"), default=None)
    if closed is None:
        return None
    return next((event for event in events[closed + 1:]
                 if event.get("method") == "session/list" and event.get("params") == {}), None)


def protocol_summary(events):
    return "\n".join(f"{index}: pid {event.get('pid')} {event.get('method') or 'response ' + str(event.get('id'))}"
                     for index, event in enumerate(events))


def eventually(check, seconds=5):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if result := check():
            return result
        time.sleep(0.01)
    raise AssertionError("Timed out waiting for the mock agent")


def watch(root, method, predicate=lambda _: True):
    return eventually(lambda: next((event for event in records(root) if event.get("method") == method
                                    and predicate(event)), None))


def agent():
    root = Path(os.environ["MITTEN_TEST_ROOT"])
    version = int(os.environ.get("MITTEN_TEST_VERSION", "1"))
    mode = os.environ.get("MITTEN_TEST_MODE", "shared")
    ids = {FIRST: "A", SECOND: "B", SAVED: "C"}
    titles = {"A": "First workspace", "B": "Second workspace", "C": "Saved workspace"}
    setup_fixture = (root / "setup-review").exists()
    permission_fixture = (root / "v2-permissions").exists()
    engine = "local"
    sessions = set()
    prompt_a = None
    prompt_b = None
    load = None
    question_sent = False
    replacement_sent = False
    a_answered = False
    catalog_queries = []
    catalog_auth = None
    catalog_url = None
    catalog_question = None
    catalog_signed_in = False
    removed_sessions = set()
    delayed_close = None
    held_title = None
    received = b""

    def reply(request, result):
        send({"id": request["id"], "result": result})

    def message(session_id, text, role="agent"):
        if version == 2:
            send_update(session_id, role + "_message", messageId=role + "-" + text,
                        content=[{"type": "text", "text": text}])
        else:
            send_update(session_id, role + "_message_chunk", content={"type": "text", "text": text})

    def finish(request, session_id, text):
        message(session_id, text)
        if version == 2:
            send_update(session_id, "state_update", state="idle", stopReason="end_turn")
        else:
            reply(request, {"stopReason": "end_turn"})
        record(root, {"method": "mock/finished", "session": session_id})

    def question(request_id, title):
        if version == 2:
            send({"id": request_id, "method": "elicitation/create",
                  "params": {"sessionId": "A", "mode": "form", "message": title,
                             "requestedSchema": {"type": "object", "required": ["answer"],
                                                 "properties": {"answer": {"type": "string"}}}}})
        else:
            send({"id": request_id, "method": "session/request_permission",
                  "params": {"sessionId": "A", "toolCall": {"toolCallId": request_id, "title": title},
                             "options": [{"optionId": "allow-a", "name": "Allow once", "kind": "allow_once"}]}})

    def permission(session, request_id, title, subject=None, reject=True):
        options = [{"optionId": "allow-" + request_id, "name": "Allow once", "kind": "allow_once"}]
        if reject:
            options.append({"optionId": "reject-" + request_id, "name": "Reject once", "kind": "reject_once"})
        send({"id": request_id, "method": "session/request_permission", "params": {
            "sessionId": session, "title": title, "description": "Review the requested operation.",
            "subject": subject, "options": options,
        }})

    def open_session(request, session):
        sessions.add(session)
        if request["method"] in {"session/load", "session/resume"}:
            if not setup_fixture:
                message(session, "Replayed " + session)
            if version == 2:
                send_update(session, "replay_complete")
                send_update(session, "state_update", state="idle")
        result = {"sessionId": session}
        if setup_fixture and request["method"] == "session/new":
            result["configOptions"] = setup_options()
        reply(request, result)
        send_update(session, "session_info_update", title=titles.get(session, session))

    def setup_options():
        key = "id" if version == 1 else "configId"
        return [{key: "engine", "name": "Compute engine", "type": "select", "currentValue": engine, "options": [
            {"value": "local", "name": "Local model"}, {"value": "remote", "name": "Remote model"},
        ]}]

    while True:
        readable = select.select([0], [], [], 0.02)[0]
        if readable:
            chunk = os.read(0, 65536)
            if not chunk:
                return
            received += chunk
            while b"\n" in received:
                line, received = received.split(b"\n", 1)
                request = json.loads(line)
                record(root, request)
                method = request.get("method")
                params = request.get("params", {})
                if method is None:
                    if request["id"] in {"question-a", "replacement-a"}:
                        result = request.get("result", {})
                        a_answered = (result.get("action") == "accept" or
                                      result.get("outcome", {}).get("optionId") == "allow-a")
                    elif request["id"] == "catalog-login":
                        assert catalog_auth and request["result"] == {"action": "accept", "content": {}}, request
                        reply(catalog_auth, {})
                        catalog_auth = None
                        catalog_signed_in = True
                    elif request["id"] == "catalog-url":
                        assert catalog_url and request["result"] == {"action": "cancel"}, request
                        cwd = catalog_url["params"].get("cwd", str(root / SAVED))
                        reply(catalog_url, {"sessions": [{"sessionId": "C", "cwd": cwd,
                                                           "title": "Signed-in catalog entry"}]})
                        catalog_url = None
                    elif request["id"] == "catalog-over-turn":
                        assert catalog_question and request["result"] == {"action": "accept", "content": {}}, request
                        reply(catalog_question, {"sessions": [{"sessionId": "C", "cwd": str(root / FIRST),
                                                                "title": "Catalog after answer"}]})
                        catalog_question = None
                elif method == "initialize":
                    if setup_fixture:
                        eventually(lambda: (root / "release-initialize").exists())
                    assert params["protocolVersion"] == version
                    if version == 1:
                        result = {"protocolVersion": 1, "agentInfo": {"name": "fixture", "version": "1"},
                                  "agentCapabilities": {"loadSession": True,
                                                        "sessionCapabilities": {"list": {}, "close": {}}}}
                        if (root / "catalog-auth").exists() or (root / "advertise-login").exists():
                            result["authMethods"] = [{"name": "Fixture sign-in", "id": "login"}]
                        if (root / "catalog-search").exists():
                            result["agentCapabilities"]["sessionCapabilities"]["delete"] = {}
                        if (root / "supports-options").exists():
                            result["agentCapabilities"]["sessionCapabilities"]["options"] = {}
                        if (root / "supports-titles").exists():
                            result["agentCapabilities"]["sessionCapabilities"]["title"] = {}
                        reply(request, result)
                    else:
                        capabilities = {"delete": {}} if (root / "catalog-search").exists() else {}
                        if (root / "supports-options").exists():
                            capabilities["options"] = {}
                        if (root / "supports-titles").exists():
                            capabilities["title"] = {}
                        reply(request, {"protocolVersion": 2, "info": {"name": "fixture", "version": "2"},
                                        "capabilities": {"session": capabilities}})
                elif method == "session/options":
                    if (root / "hold-options").exists():
                        eventually(lambda: not (root / "hold-options").exists())
                    reply(request, {"configOptions": setup_options()})
                elif method == "session/list":
                    if setup_fixture:
                        reply(request, {"sessions": [
                            {"sessionId": "legacy", "cwd": str(root / FIRST), "title": "Past session without a date"},
                            {"sessionId": "C", "cwd": str(root / SAVED), "title": "Dated workspace",
                             "updatedAt": "2026-06-03T01:02:03+02:00"},
                        ]})
                    elif (root / "catalog-auth").exists():
                        if not catalog_signed_in:
                            send({"id": request["id"], "error": {"code": -32000, "message": "Catalog needs login"}})
                        else:
                            catalog_url = request
                            send({"id": "catalog-url", "method": "elicitation/create",
                                  "params": {"requestId": request["id"], "mode": "url",
                                             "message": "Review catalog link", "elicitationId": "catalog",
                                             "url": "https://example.test/catalog"}})
                    elif (root / "catalog-with-turn").exists():
                        catalog_question = request
                        send({"id": "catalog-over-turn", "method": "elicitation/create",
                              "params": {"requestId": request["id"], "mode": "form",
                                         "message": "Confirm catalog query?",
                                         "requestedSchema": {"type": "object"}}})
                    elif params == {} and (root / "hold-catalog").exists():
                        catalog_queries.append(request)
                        if len(catalog_queries) == 2:
                            for old in catalog_queries[:-1]:
                                reply(old, {"sessions": [{"sessionId": "old", "title": "Obsolete catalog entry"}]})
                            reply(request, {"sessions": [{"sessionId": "latest", "title": "Latest catalog entry"}]})
                    elif (root / "catalog-search").exists():
                        if params.get("cursor") == "page-two":
                            reply(request, {"sessions": [{"sessionId": "page-two-id", "cwd": f"{root}/{FIRST}/../{FIRST}/",
                                                          "title": "Local Needle", "updatedAt": "2026-01-01T00:00:00Z"}]})
                        else:
                            entries = [
                                {"sessionId": "catalog-alpha", "cwd": f"{root}/{FIRST}/.//", "title": "Local Alpha",
                                 "updatedAt": "2025-01-01T00:00:00Z"},
                                {"sessionId": "catalog-kept", "cwd": f"{root}/first alias/", "title": "Local Keeper"},
                                {"sessionId": "other-id", "cwd": str(root / SECOND), "title": "Other catalog entry"},
                                {"sessionId": "missing-id"},
                            ]
                            reply(request, {"sessions": [entry for entry in entries
                                                         if entry["sessionId"] not in removed_sessions],
                                            "nextCursor": "page-two"})
                    else:
                        entries = [{"sessionId": value, "cwd": str(root / folder), "title": titles[value]}
                                   for folder, value in ids.items()]
                        if (root / "switch-paged").exists() and "cwd" not in params:
                            if params.get("cursor") == "saved-next":
                                reply(request, {"sessions": entries[2:]})
                            else:
                                reply(request, {"sessions": entries[:2], "nextCursor": "saved-next"})
                        else:
                            reply(request, {"sessions": entries})
                elif method == "authenticate":
                    assert params == {"methodId": "login"}, request
                    catalog_auth = request
                    send({"id": "catalog-login", "method": "elicitation/create",
                          "params": {"requestId": request["id"], "mode": "form", "message": "Continue catalog login?",
                                     "requestedSchema": {"type": "object"}}})
                elif method in {"session/new", "session/load", "session/resume"}:
                    if mode == "per-session" and sessions:
                        send({"id": request["id"], "error": {"code": -32010, "message": "One session per child"}})
                        continue
                    session = params.get("sessionId") or ids[Path(params["cwd"]).name]
                    if setup_fixture and method == "session/new" and session == "A":
                        eventually(lambda: (root / "release-new").exists())
                    if (root / "auth-first-open").exists():
                        (root / "auth-first-open").unlink()
                        send({"id": request["id"], "error": {"code": -32000, "message": "Sign in first"}})
                    elif method == "session/load" and session == "A" and (root / "refuse-startup").exists():
                        (root / "refuse-startup").unlink()
                        question("startup-load-permission", "Startup replay permission")
                        send({"id": request["id"], "error": {"code": -32603, "message": "Startup A refused"}})
                    elif method == "session/new" and session == "B" and (root / "refuse-new-b").exists():
                        (root / "refuse-new-b").unlink()
                        send({"id": request["id"], "error": {"code": -32603, "message": "New B refused"}})
                    elif session == "C" and (root / "fail-open").exists():
                        send({"id": request["id"], "error": {"code": -32010, "message": "Opening C refused"}})
                    elif session == "C" and (root / "delay-load").exists():
                        load = request
                    else:
                        open_session(request, session)
                elif method == "session/set_config_option" and setup_fixture:
                    assert params["configId"] == "engine", params
                    engine = params["value"]
                    reply(request, {"configOptions": setup_options()})
                elif method == "session/prompt":
                    session = params["sessionId"]
                    first_text = params["prompt"][0].get("text")
                    if version == 2:
                        send_update(session, "state_update", state="running")
                        message(session, first_text, role="user")
                        reply(request, {"messageId": "user-" + first_text})
                    if session == "A":
                        prompt_a = request
                        message("A", "Job A started")
                    else:
                        prompt_b = request
                        message("B", "Job B started")
                elif method == "session/close":
                    if params["sessionId"] == "A" and (root / "hold-close").exists():
                        delayed_close = request
                    else:
                        sessions.discard(params["sessionId"])
                        reply(request, {})
                elif method == "session/delete" and (root / "catalog-search").exists():
                    removed_sessions.add(params["sessionId"])
                    reply(request, {})
                elif method == "session/set_title":
                    # Normalize like real adapters and omit session_info_update so the reply alone updates the UI.
                    if "reject" in params["title"]:
                        send({"id": request["id"], "error": {"code": -32602, "message": "Title rejected"}})
                    else:
                        titles[params["sessionId"]] = " ".join(params["title"].split())
                        if (root / "hold-title").exists():
                            held_title = request
                        else:
                            reply(request, {"title": titles[params["sessionId"]]})
                elif method == "session/cancel":
                    pass
                else:
                    raise AssertionError(request)

        if prompt_a and (root / "request-a").exists() and not question_sent:
            question("question-a", "Approve job A")
            question_sent = True
        pending_permissions = root / "send-permissions.json"
        if pending_permissions.exists():
            messages = json.loads(pending_permissions.read_text())
            pending_permissions.unlink()
            for incoming in messages:
                send(incoming)
        if permission_fixture and (root / "request-permissions").exists():
            (root / "request-permissions").unlink()
            send_update("A", "tool_call_update", toolCallId="read", title="Read A notes",
                        rawInput={"path": "a-notes.txt"})
            permission("A", "a-first", "Review first A permission",
                       {"type": "tool_call", "toolCall": {"toolCallId": "read"}})
            send_update("B", "state_update", state="requires_action")
            permission("B", "b-command", "Review B command",
                       {"type": "command", "command": "printf fixture", "cwd": str(root / SECOND)})
            permission("B", "b-dismiss", "Review an allow-only operation", reject=False)
        if permission_fixture and (root / "withdraw-a-permission").exists():
            (root / "withdraw-a-permission").unlink()
            send({"method": "$/cancel_request", "params": {"requestId": "a-first"}})
            permission("A", "a-replacement", "Review replacement A permission")
        if question_sent and (root / "replace-question").exists() and not replacement_sent:
            send({"method": "$/cancel_request", "params": {"requestId": "question-a"}})
            question("replacement-a", "Replacement for A")
            replacement_sent = True
        if prompt_a and a_answered and (root / "complete-a").exists():
            finish(prompt_a, "A", "Job A completed")
            (root / "a-completed").touch()
            prompt_a = None
        if prompt_b and (root / "complete-b").exists():
            finish(prompt_b, "B", "Job B completed")
            prompt_b = None
        if load and (root / "finish-load").exists():
            open_session(load, "C")
            record(root, {"method": "mock/loaded", "session": "C"})
            load = None
        if held_title and (root / "release-title").exists():
            reply(held_title, {"title": titles[held_title["params"]["sessionId"]]})
            held_title = None
        if delayed_close and (root / "release-close").exists():
            (root / "release-close").unlink()
            if (root / "reject-close").exists():
                send({"id": delayed_close["id"], "error": {"code": -32603, "message": "Close refused"}})
            else:
                sessions.discard(delayed_close["params"]["sessionId"])
                reply(delayed_close, {})
            record(root, {"method": "mock/close-replied", "request": delayed_close["id"]})
            delayed_close = None


def edit(file):
    root = Path(os.environ["MITTEN_TEST_ROOT"])
    assert Path.cwd() == root / SECOND
    draft = Path(file)
    assert draft.read_text() == '@"data with spaces.txt" B draft with spaces'
    (root / "complete-a").touch()
    eventually(lambda: (root / "a-completed").exists())
    draft.write_text("Edited B draft", encoding="utf-8")


class Terminal:
    def __init__(self, executable, root, *, preset=False, resume=False, version=1, mode="shared", log=False, home=None,
                 size=(27, 108), create=True):
        self.root = root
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
        argv += ["fixture"] if preset else ["--", sys.executable, TEST_PATH, "--agent"]
        self.pid, self.fd = spawn_mitten(argv, cwd=root / FIRST, size=size, config_home=root, **env)
        self.changed = threading.Condition()
        self.output = bytearray()
        self.eof = False
        self.reader = threading.Thread(target=self.read_output, daemon=True)
        self.reader.start()
        if create and not resume:
            self.wait("Tab scope", strip_sgr=True)
            auth_required = (root / "auth-first-open").exists()
            self.send(b"\r")
            if not auth_required:
                self.wait("Create session")
                self.send(b"\r")

    def read_output(self):
        try:
            while data := os.read(self.fd, 65536):
                with self.changed:
                    self.output.extend(data)
                    self.changed.notify_all()
        except OSError as error:
            if error.errno not in {errno.EIO, errno.EBADF}:
                raise
        finally:
            with self.changed:
                self.eof = True
                self.changed.notify_all()

    def send(self, data):
        os.write(self.fd, data)

    def wait(self, marker, *, strip_sgr=False):
        if strip_sgr:
            gap = rb"(?:" + SGR + rb")*"
            needle = re.compile(gap.join(re.escape(character.encode()) for character in marker))
        else:
            needle = marker.encode() if isinstance(marker, str) else marker
        deadline = time.monotonic() + 6
        with self.changed:
            while True:
                matched_end = find_marker_end(self.output, needle)
                end = self.output.find(b"\0", matched_end) if matched_end >= 0 else -1
                if end >= 0:
                    frame = bytes(self.output[:end + 1])
                    del self.output[:end + 1]
                    return frame
                remaining = deadline - time.monotonic()
                assert remaining > 0 and not self.eof, f"Missing {marker!r} in {self.output[-3000:]!r}"
                self.changed.wait(remaining)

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
        deadline = time.monotonic() + 4
        seen = set()
        with self.changed:
            while len(seen) < 2:
                if match := pattern.search(self.output):
                    seen.add(match[1])
                    del self.output[:match.end()]
                else:
                    remaining = deadline - time.monotonic()
                    assert remaining > 0 and not self.eof, f"Missing spinner updates in {self.output[-800:]!r}"
                    self.changed.wait(remaining)

    def cmd(self, command, *, confirm=True):
        self.send(b"\x1bx" + command.encode() + b"\r")

        if confirm and command.split(" ", 1)[0] == "new-session":
            self.wait("Create session")
            self.send(b"\r")

    def switch(self, key):
        self.send(b"\x18b")
        self.wait("Open sessions")
        self.send(key + b"\r")

    def close(self, *, confirm_running=False):
        self.send(b"\x18\x03")
        if confirm_running:
            self.wait(QUIT_WARNING)
            self.send(b"y")
        self.wait(LEAVE_SCREEN)
        self.check_exit()

    def check_exit(self):
        pid, status = eventually(lambda: (result if (result := os.waitpid(self.pid, os.WNOHANG))[0] else None))
        assert pid == self.pid
        self.pid = None
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status

    def cleanup(self):
        if self.pid is not None:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.waitpid(self.pid, 0)
        os.close(self.fd)
        self.reader.join(timeout=1)


def setup(root):
    for folder in (FIRST, SECOND, SAVED, "mitten"):
        (root / folder).mkdir()
    (root / SECOND / "data with spaces.txt").write_text("Attachment data", encoding="utf-8")
    editor = json.dumps([sys.executable, TEST_PATH, "--edit"])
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
            tty.wait("second folder")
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
            tty.wait("second folder")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.send(b"@")
            tty.wait("data with spaces.txt")
            tty.send(b"data\t\r")
            tty.wait('@"data with spaces.txt"')
            tty.send(b" B draft with spaces")
            tty.wait("B draft with spaces")

            (root / "request-a").touch()
            tty.send(b"\x18b")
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

            tty.send(b"\x18b")
            tty.wait("Switch session · all directories")
            scope = {}
            first_catalog = watch(root, "session/list", lambda e: e["id"] > sent["id"] and e["params"] == scope)
            tty.send(b"\x07")
            tty.send(b"\x18b")
            watch(root, "session/list", lambda e: e["id"] > first_catalog["id"] and e["params"] == scope)
            assert "Switch session · all directories".encode() in tty.wait("Saved workspace")
            (root / "delay-load").touch()
            tty.send(b"\x13Saved workspace\r")
            watch(root, "session/load", lambda e: e["params"]["sessionId"] == "C")
            tty.switch(b"\x1b[A")
            tty.wait("Job A completed")
            tty.send(b"Draft kept during load")
            tty.wait("Draft kept during load")
            (root / "finish-load").touch()
            watch(root, "mock/loaded")
            tty.send(b"!")
            tty.wait("Draft kept during load!")
            tty.send(b"\x15")
            tty.switch(b"\x1b[B")
            tty.wait("Job B completed")
            tty.send(b"Discard me")
            tty.wait("Discard me")
            tty.send(b"\x18k")
            tty.wait("Discard unsent draft")
            tty.send(b"n")
            tty.wait("Discard me")
            tty.send(b"\x18ky")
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
            tty.wait(READY)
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


def overrides_and_empty(executable):
    with TemporaryDirectory(prefix="mitten-buffer-keys-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "mitten" / "keybindings.yml").write_text(
            'bindings:\n  "C-x b": switch-session\n  "C-x C-b": ""\n  "C-x t": switch-session\n', encoding="utf-8")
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


def write_preset(root, mode):
    config = root / "mitten" / "config.yml"
    editor = json.dumps([sys.executable, TEST_PATH, "--edit"])
    args = json.dumps([TEST_PATH, "--agent"])
    config.write_text(f"""editor: {editor}
agents:
  fixture:
    command: {json.dumps(sys.executable)}
    args: {args}
    connection-mode: {mode}
""", encoding="utf-8")


def exited(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return True
    return False


def dedicated_tui(executable):
    with TemporaryDirectory(prefix="mitten-dedicated-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, "per-session")
        tty = Terminal(executable, root, preset=True, mode="per-session", log=True)
        try:
            tty.wait(READY)
            tty.send(b"Start A\r")
            tty.wait("Job A started")
            first = watch(root, "session/prompt", lambda e: e["params"]["sessionId"] == "A")
            tty.cmd("new-session ../second folder")
            tty.wait("second folder")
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
            # The switcher's status column also shows Disconnected. Wait for the transcript diagnostic, which only
            # the conversation view renders, before checking that frame for the disconnected state and prompt.
            frame = last_complete_frame(tty.wait("Agent connection", strip_sgr=True))
            assert b"Disconnected" in frame and "══".encode() in frame, frame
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

            tty.send(b"\x18b")
            watch(root, "session/list", lambda e: e["pid"] == second["pid"] and e["id"] > second["id"])
            tty.send(b"\x13First workspace")
            tty.wait("First workspace")
            tty.send(b"\r")
            tty.wait("Replayed A")
            assert len([e for e in records(root) if e.get("method") == "session/load"]) == 1

            (root / "fail-open").touch()
            tty.cmd("new-session ../saved folder", confirm=False)
            failed = watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SAVED))
            eventually(lambda: exited(failed["pid"]))
            tty.wait("Could not open the session")
            assert len([e for e in records(root) if e.get("method") == "session/new" and
                        e["params"]["cwd"] == str(root / SAVED)]) == 1

            tty.send(b"\x18b")
            tty.wait("Open sessions")
            tty.send(b"\x1b[B\x1b[B\x18k")
            tty.send(b"\x07")
            tty.send(b"\x18k")
            eventually(lambda: exited(replacement["pid"]))
            tty.wait("Job B completed")
            tty.send(b"\x18k")
            tty.wait("No open sessions")
            eventually(lambda: exited(second["pid"]))

            tty.send(b"\x18b")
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
            tty.cmd("new-session ../second folder", confirm=False)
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
        try:
            tty.wait(READY)
            recent = watch(root, "session/list")
            (root / "hold-catalog").touch()
            tty.send(b"\x18b")
            tty.wait("Loading sessions")
            first = watch(root, "session/list", lambda e: e["id"] > recent["id"])
            tty.send(b"\x07Continue during catalog\r")
            tty.wait("Job A started")
            prompt = watch(root, "session/prompt")
            assert prompt["id"] > first["id"] and prompt["pid"] == first["pid"], prompt

            tty.send(b"\x18b")
            result = tty.wait("Latest catalog entry")
            assert b"Obsolete catalog entry" not in result
            second = watch(root, "session/list", lambda e: e["id"] > prompt["id"])
            assert first["params"] == second["params"] == {}
            tty.send(b"\x07")
            tty.close(confirm_running=True)
        finally:
            tty.cleanup()


def catalog_search(executable, version):
    with TemporaryDirectory(prefix="mitten-catalog-search-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "catalog-search").touch()
        (root / "first alias").symlink_to(root / FIRST, target_is_directory=True)
        tty = Terminal(executable, root, version=version)
        try:
            tty.wait(READY)
            recent = watch(root, "session/list")
            tty.send(b"\x18b")
            first = watch(root, "session/list", lambda event: event["id"] > recent["id"])
            assert first["params"] == {}, first
            frame = last_complete_frame(tty.wait("n more", strip_sgr=True))
            assert "Switch session · all directories".encode() in frame, frame[-3500:]
            # Long paths are shortened from the left, so match the tail that survives at any temporary path length.
            # The exact cwd of the request is asserted through the session/list parameters.
            assert os.fsencode(f"{root.name}/{FIRST}") in frame, frame[-3500:]
            assert b"Local Alpha" in frame and b"Local Keeper" in frame, frame[-3500:]
            assert frame.index(b"Local Alpha") < frame.index(b"Local Keeper") < frame.index(b"Other catalog entry") < frame.index(b"Unknown directory") < frame.index(b"Untitled session"), frame[-3500:]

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

            tty.send(b"\x18d")
            tty.wait("Remove this session from the session list?")
            tty.send(b"y")
            assert watch(root, "session/delete")["params"] == {"sessionId": "catalog-kept"}
            tty.wait("C-x d remove", strip_sgr=True)

            tty.send(b"\x07")
            tty.wait("C-s search", strip_sgr=True)
            tty.send(b"\x13PAGE-TWO-ID\r")
            reopen = "session/load" if version == 1 else "session/resume"
            saved = watch(root, reopen)
            assert saved["params"]["sessionId"] == "page-two-id", saved
            assert saved["params"]["cwd"] == str(root / FIRST), saved
            tty.wait("Replayed page-two-id")

            tty.send(b"\x18b\t\x13SECOND FOLDER")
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
            tty.cmd("rename-session")
            tty.wait("This agent does not support renaming sessions.")
            tty.send(b"\x18b")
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

            tty.send(b"\x18b")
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
        (root / "hold-title").touch()
        tty = Terminal(executable, root, size=(24, 80), create=False)
        try:
            tty.wait("Saved workspace")
            tty.send(b"\x1b[B\x1b[B")
            tty.send(b"r")
            frame = re.sub(SGR, b"", last_complete_frame(tty.wait("Enter rename", strip_sgr=True)))
            assert b"Title Saved workspace" in frame, frame[-3000:]
            tty.send(b"\x01\x0bHeld C\r")
            assert watch(root, "session/set_title")["params"] == {"sessionId": "C", "title": "Held C"}
            tty.wait("Renaming the session")
            tty.send(b"\r")
            assert watch(root, "session/load")["params"]["sessionId"] == "C"
            tty.wait("Replayed C")
            (root / "release-title").touch()
            tty.wait("Renamed the session to Held C")
            tty.close()
        finally:
            tty.cleanup()


def combined_switcher(executable, version):
    with TemporaryDirectory(prefix="mitten-combined-switcher-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=version, home=root)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait("/second folder")
            tty.send(b"\x18b")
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
            tty.send(b"\x18b")
            frame = last_complete_frame(tty.wait("n more", strip_sgr=True))
            prompt_rows = ["› kept draft".encode(), b"  second draft"]
            assert [re.sub(SGR, b"", row).rstrip() for row in frame.split(b"\r\n")[-4:-2]] == prompt_rows, frame
            tty.send(b"\x1b[B\x0b")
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
            tty.wait("n more", strip_sgr=True)
            tty.send(b"n")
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

            tty.send(b"\x18b")
            tty.wait("n more", strip_sgr=True)
            tty.send(b"\x13SAVED")
            tty.wait("No matches on loaded pages")
            tty.send(b"\t\x13")
            tty.wait("No matching saved sessions")
            tty.send(b"\t")
            frame = last_complete_frame(tty.wait("Saved workspace"))
            assert "Switch session · all directories".encode() in frame, frame
            assert b"SAVED" in frame and b"Second workspace" not in frame, frame
            tty.send(b"\x18k\r")
            tty.wait("Replayed C")
            load = watch(root, "session/load" if version == 1 else "session/resume")
            assert load["pid"] == running["pid"], load
            assert load["params"]["sessionId"] == "C" and load["params"]["cwd"] == str(root / SAVED), load
            assert not any(e.get("method") == "session/close" for e in records(root))
            tty.send(b"\x18b")
            tty.wait("Open sessions", strip_sgr=True)
            tty.send(b"\x07")
            tty.wait("Replayed C")
            tty.send(b"\x18b")
            tty.wait("Open sessions")
            tty.send(b"\x1b[A\x1b[A\x0b")
            tty.wait("Discard unsent draft")
            tty.send(b"y")
            watch(root, "session/close", lambda e: e["params"]["sessionId"] == "A")
            tty.wait("C-k close", strip_sgr=True)
            tty.send(b"\x0b")
            watch(root, "session/close", lambda e: e["params"]["sessionId"] == "B")
            tty.send(b"\x07")
            tty.wait("Replayed C")
            tty.close()
        finally:
            tty.cleanup()


def echo_row(frame):
    return re.sub(ANSI_CSI, b"", frame.split(b"\r\r\n")[-1]).strip()


def background_notices(executable, version):
    with TemporaryDirectory(prefix="mitten-background-notices-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root, version=version)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait("/second folder")
            tty.send(b"Hold B\r")
            tty.wait("Job B started")
            tty.switch(b"\x1b[A")
            tty.wait("/first")

            (root / "complete-b").touch()
            frame = last_complete_frame(tty.wait("1 completed"))
            assert "● 1 completed".encode() in echo_row(frame), frame

            tty.switch(b"\x1b[B")
            frame = last_complete_frame(tty.wait("Job B completed"))
            assert b"1 completed" not in frame, frame
            tty.switch(b"\x1b[A")
            tty.send(b"Hold A\r")
            tty.wait("Job A started")
            tty.switch(b"\x1b[B")
            (root / "request-a").touch()
            frame = last_complete_frame(tty.wait("1 waiting"))
            assert b"! 1 waiting" in echo_row(frame), frame

            tty.switch(b"\x1b[A")
            frame = last_complete_frame(tty.wait("Approve job A"))
            assert b"1 waiting" not in frame, frame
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
            tty.wait("/second folder")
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
            tty.wait("/second folder")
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

            tty.send(b"\x18b")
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

        def deliver(*messages):
            staging = root / "permissions-staging.json"
            staging.write_text(json.dumps(messages))
            staging.rename(root / "send-permissions.json")

        def expect_pending(request_id):
            assert not any(event.get("id") == request_id for event in records(root)), records(root)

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

        def deliver(*messages):
            staging = root / "permissions-staging.json"
            staging.write_text(json.dumps(messages))
            staging.rename(root / "send-permissions.json")

        def expect_pending(request_id):
            assert not any(e.get("id") == request_id for e in records(root)), records(root)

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
            tty.send(b"\x1bv" * 10)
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
            tty.send(b"\x18b")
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
            tty.send(b"\x18k")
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
            tty.send(b"\x18b")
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


def setup_review(executable, version):
    for precreation in (True, False):
        with TemporaryDirectory(prefix="mitten-setup-review-") as temporary:
            root = Path(temporary).resolve()
            setup(root)
            (root / "setup-review").touch()
            if precreation:
                (root / "supports-options").touch()
            tty = Terminal(executable, root, version=version, create=False, size=(24, 80))
            try:
                tty.wait("New session")
                assert not any(e.get("method") == "session/new" for e in records(root))
                (root / "release-initialize").touch()
                (root / "release-new").touch()
                tty.wait("Dated workspace")
                if precreation:
                    (root / "hold-options").touch()
                    tty.send(b"\r")
                    watch(root, "session/options")
                    tty.send(b"\x07")
                    tty.wait("No open sessions")
                    (root / "hold-options").unlink()
                    tty.wait("Dated workspace")
                    assert not any(e.get("method") == "session/new" for e in records(root))
                tty.send(b"\r")
                tty.wait("Create session")
                creates = lambda: [e for e in records(root) if e.get("method") == "session/new"]
                assert len(creates()) == (0 if precreation else 1)
                tty.send(b"\x07")
                tty.wait("No open sessions")
                if not precreation:
                    watch(root, "session/close")
                tty.wait("Dated workspace")
                tty.send(b"\r")
                tty.wait("Create session")
                tty.send(b"\x10\r")
                tty.wait("Local model (current)")
                tty.send(b"\x0e\r")
                tty.wait("Remote model")
                tty.send(b"\x0e\r")
                eventually(lambda: len(creates()) == (1 if precreation else 2))
                if precreation:
                    assert creates()[-1]["params"]["configOptions"][0]["value"] == "remote"
                tty.send(b"hello\r")
                watch(root, "session/prompt")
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
            tty = Terminal(executable, root, preset=True)
            try:
                original = watch(root, "session/new")
                if mode == "per-session":
                    tty.wait("Authentication required")
                    tty.send(b"\x18k")
                    tty.wait("No open sessions")
                    tty.cmd("new-session")
                    tty.wait(READY)
                    reopened = watch(root, "session/new", lambda e: e["id"] > original["id"])
                    assert reopened["pid"] == original["pid"], reopened
                else:
                    tty.wait(READY)
                tty.send(b"\x18k")
                tty.wait("No open sessions")
                # The empty switcher opens the catalog. A shared preset lists on the idle connection, while a
                # per-session preset starts a catalog-only child. Wait for that listing so a late child start
                # is not counted as part of the failed restart below.
                catalog = eventually(lambda: switcher_listing(records(root)))
                assert (catalog["pid"] == original["pid"]) == (mode == "per-session"), protocol_summary(records(root))
                started = initializations(records(root))
                # mode names the replacement preset: the original shared preset initializes once, while the original
                # per-session preset adds the catalog-only child.
                assert len(started) == (1 if mode == "per-session" else 2), protocol_summary(records(root))

                (root / "mitten" / "config.yml").write_text("agents: [broken", encoding="utf-8")
                tty.cmd(restart)
                tty.wait("Could not reload the agent preset")
                events = records(root)
                assert initializations(events) == started, protocol_summary(events)
                write_preset(root, mode)
                tty.cmd(restart)
                tty.wait(READY)
                fresh = watch(root, "session/new", lambda e: e["pid"] != original["pid"])
                assert fresh["params"]["cwd"] == str(root / FIRST), fresh
                eventually(lambda: exited(original["pid"]))

                tty.cmd("new-session ../second folder")
                second = watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
                assert (fresh["pid"] == second["pid"]) == (mode == "shared"), (fresh, second)
                tty.close()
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
            tty.cmd("new-session ../second folder", confirm=False)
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
            tty.send(b"\x18k")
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
        (root / "hold-close").touch()
        (root / "reject-close").touch()
        tty = Terminal(executable, root)
        try:
            tty.wait(READY)
            tty.cmd("new-session ../second folder")
            tty.wait("/second folder")
            tty.switch(b"\x1b[A")
            tty.wait("/first")
            tty.send(b"\x18k")
            tty.wait("┄")
            first = watch(root, "session/close")
            assert first["params"]["sessionId"] == "A", first
            tty.send(b"blocked first draft\r")
            tty.switch(b"\x1b[B")
            tty.send(b"Editable B draft")
            buffer_b = tty.wait("Editable B draft")
            assert b"blocked first draft" not in buffer_b, buffer_b[-3500:]

            (root / "release-close").touch()
            watch(root, "mock/close-replied", lambda e: e["request"] == first["id"])
            tty.switch(b"\x1b[A")
            tty.wait("Close refused")
            tty.send(b"Editable A draft")
            buffer_a = tty.wait("Editable A draft")
            assert b"blocked first draft" not in buffer_a, buffer_a[-3500:]
            tty.send(b"\x01\x0b")
            (root / "reject-close").unlink()
            tty.send(b"\x18k")
            tty.wait("┄")
            second = watch(root, "session/close", lambda e: e["id"] > first["id"])
            tty.send(b"blocked final draft\r")
            tty.switch(b"\x1b[B")
            buffer_b = tty.wait("Editable B draft")
            assert b"blocked final draft" not in buffer_b, buffer_b[-3500:]

            (root / "release-close").touch()
            watch(root, "mock/close-replied", lambda e: e["request"] == second["id"])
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
        tty = Terminal(executable, root, preset=True, mode="per-session")
        try:
            tty.wait(READY)
            first = watch(root, "session/new")
            tty.cmd("new-session ../second folder")
            tty.wait("/second folder")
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
            (root / "permissions-staging.json").write_text(json.dumps([question]))
            (root / "permissions-staging.json").rename(root / "send-permissions.json")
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
    with TemporaryDirectory(prefix=f"mitten-v{version}-{mode}-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        write_preset(root, mode)
        preset = version == 2 or mode == "per-session"
        resume = version == 2
        tty = Terminal(executable, root, version=version, mode=mode, preset=preset, resume=resume)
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
            tty.wait("second folder")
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

            tty.send(b"\x18b")
            tty.wait("Saved workspace")
            first_spinner = (6, 1, False)
            second_spinner = (7, 1, True)
            tty.check_spinner_updates(first_spinner, second_spinner)

            (root / "request-a").touch()
            tty.wait("Action required")
            tty.check_spinner_updates(second_spinner)
            tty.send(b"\x1b[A\r")
            tty.wait("Approve job A")
            if version == 1:
                tty.send(b"\t")
                tty.wait("Allow once")
            else:
                tty.send(b"Matrix answer")
                tty.wait("Matrix answer")
                tty.switch(b"\x1b[B")
                tty.wait("Job B started")
                tty.switch(b"\x1b[A")
                tty.wait("Matrix answer")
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
            result = tty.wait("Job B completed")
            assert READY.search(result) and b"Job A completed" not in result[-3500:], result[-3500:]
            (root / "complete-a").touch()
            watch(root, "mock/finished", lambda e: e["session"] == "A")
            tty.switch(b"\x1b[A")
            result = tty.wait("Job A completed")
            assert READY.search(result) and b"Job B completed" not in result[-3500:], result[-3500:]
            tty.close()
            for pid in {first["pid"], second["pid"]}:
                eventually(lambda: exited(pid))
        finally:
            tty.cleanup()


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--edit":
        edit(sys.argv[2])
    elif len(sys.argv) > 2 and sys.argv[2] == "matrix":
        matrix(sys.argv[1], int(sys.argv[3]), sys.argv[4])
    elif len(sys.argv) > 2 and sys.argv[2] == "dedicated":
        dedicated_tui(sys.argv[1])
        shared_rejection(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "catalog-isolation":
        catalog_isolation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "catalog-search":
        catalog_search(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "rename-sessions":
        rename_sessions(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "combined-switcher":
        combined_switcher(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) > 2 and sys.argv[2] == "v2-permissions":
        v2_permissions(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "background-notices":
        background_notices(sys.argv[1], int(sys.argv[3]))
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
    elif len(sys.argv) > 2 and sys.argv[2] == "setup-review":
        setup_review(sys.argv[1], int(sys.argv[3]))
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
    elif len(sys.argv) > 2 and sys.argv[2] == "quit-waiting-confirmation":
        quit_waiting_confirmation(sys.argv[1])
    elif len(sys.argv) > 2 and sys.argv[2] == "attachment-queue":
        attachment_queue(sys.argv[1])
    else:
        shared_tui(sys.argv[1])
        overrides_and_empty(sys.argv[1])
