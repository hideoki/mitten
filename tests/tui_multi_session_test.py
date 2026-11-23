import json
import os
from pathlib import Path
import pty
import select
import signal
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from tui_spinner_test import get_output, set_size


FIRST = "first"
SECOND = "second folder"
SAVED = "saved folder"
TEST_PATH = str(Path(__file__).resolve())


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
    sessions = set()
    prompt_a = None
    prompt_b = None
    load = None
    question_sent = False
    replacement_sent = False
    a_answered = False
    received = b""

    def send(message):
        print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)

    def reply(request, result):
        send({"id": request["id"], "result": result})

    def update(session_id, kind, **fields):
        send({"method": "session/update", "params": {"sessionId": session_id,
                                                   "update": {"sessionUpdate": kind, **fields}}})

    def message(session_id, text, role="agent"):
        if version == 2:
            update(session_id, role + "_message", messageId=role + "-" + text,
                   content=[{"type": "text", "text": text}])
        else:
            update(session_id, role + "_message_chunk", content={"type": "text", "text": text})

    def finish(request, session_id, text):
        message(session_id, text)
        if version == 2:
            update(session_id, "state_update", state="idle", stopReason="end_turn")
        else:
            reply(request, {"stopReason": "end_turn"})
        record(root, {"method": "mock/finished", "session": session_id})

    def question(request_id, title):
        if version == 2:
            send({"id": request_id, "method": "elicitation/create",
                  "params": {"sessionId": "A", "mode": "form", "message": title,
                             "requestedSchema": {"type": "object"}}})
        else:
            send({"id": request_id, "method": "session/request_permission",
                  "params": {"sessionId": "A", "toolCall": {"toolCallId": request_id, "title": title},
                             "options": [{"optionId": "allow-a", "name": "Allow once", "kind": "allow_once"}]}})

    def open_session(request, session):
        sessions.add(session)
        if request["method"] in {"session/load", "session/resume"}:
            message(session, "Replayed " + session)
            if version == 2:
                update(session, "replay_complete")
                update(session, "state_update", state="idle")
        reply(request, {"sessionId": session})
        update(session, "session_info_update", title=titles[session])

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
                elif method == "initialize":
                    assert params["protocolVersion"] == version
                    if version == 1:
                        reply(request, {"protocolVersion": 1, "agentInfo": {"name": "fixture", "version": "1"},
                                        "agentCapabilities": {"loadSession": True,
                                                              "sessionCapabilities": {"list": {}, "close": {}}}})
                    else:
                        reply(request, {"protocolVersion": 2, "info": {"name": "fixture", "version": "2"},
                                        "capabilities": {"session": {}}})
                elif method == "session/list":
                    reply(request, {"sessions": [{"sessionId": value, "cwd": str(root / folder),
                                                  "title": titles[value]} for folder, value in ids.items()]})
                elif method in {"session/new", "session/load", "session/resume"}:
                    if mode == "per-session" and sessions:
                        send({"id": request["id"], "error": {"code": -32000, "message": "One session per child"}})
                        continue
                    session = params.get("sessionId") or ids[Path(params["cwd"]).name]
                    if session == "C" and (root / "delay-load").exists():
                        load = request
                    else:
                        open_session(request, session)
                elif method == "session/prompt":
                    session = params["sessionId"]
                    first_text = params["prompt"][0].get("text")
                    if version == 2:
                        update(session, "state_update", state="running")
                        message(session, first_text, role="user")
                        reply(request, {"messageId": "user-" + first_text})
                    if session == "A":
                        prompt_a = request
                        message("A", "Job A started")
                    else:
                        prompt_b = request
                        message("B", "Job B started")
                elif method == "session/close":
                    sessions.discard(params["sessionId"])
                    reply(request, {})
                elif method == "session/cancel":
                    pass
                else:
                    raise AssertionError(request)

        if prompt_a and (root / "request-a").exists() and not question_sent:
            question("question-a", "Approve job A")
            question_sent = True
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


def edit(file):
    root = Path(os.environ["MITTEN_TEST_ROOT"])
    assert Path.cwd() == root / SECOND
    draft = Path(file)
    assert draft.read_text() == "B draft with spaces"
    (root / "complete-a").touch()
    eventually(lambda: (root / "a-completed").exists())
    draft.write_text("Edited B draft", encoding="utf-8")


class Terminal:
    def __init__(self, executable, root, *, preset=False, resume=False, version=1, mode="shared"):
        self.root = root
        config = root / "mitten"
        config.mkdir(exist_ok=True)
        child, self.fd = pty.fork()
        if child == 0:
            os.chdir(root / FIRST)
            set_size(0, 27, 108)
            env = dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=str(root),
                       MITTEN_TEST_ROOT=str(root), MITTEN_TEST_VERSION=str(version), MITTEN_TEST_MODE=mode)
            argv = [executable, "--acp-version", str(version)]
            if resume:
                argv += ["--resume", "A"]
            argv += ["fixture"] if preset else ["--", sys.executable, TEST_PATH, "--agent"]
            os.execve(executable, argv, env)
        self.pid = child

    def send(self, data):
        os.write(self.fd, data)

    def wait(self, marker):
        return get_output(self.fd, 6, marker.encode())

    def cmd(self, command):
        self.send(b"\x1bx" + command.encode() + b"\r")

    def switch(self, key):
        self.send(b"\x18b")
        self.wait("Open buffers")
        self.send(key + b"\r")

    def close(self):
        self.send(b"\x18\x03")
        self.wait("\x1b[?1049l")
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


def setup(root):
    for folder in (FIRST, SECOND, SAVED, "mitten"):
        (root / folder).mkdir()
    (root / SECOND / "data with spaces.txt").write_text("Attachment data", encoding="utf-8")
    editor = json.dumps([sys.executable, TEST_PATH, "--edit"])
    (root / "mitten" / "config.yml").write_text(f"editor: {editor}\n", encoding="utf-8")


def shared_tui(executable):
    with TemporaryDirectory(prefix="mitten-buffers-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        tty = Terminal(executable, root)
        try:
            tty.wait("Ready")
            tty.send(b"Start A\r")
            tty.wait("Job A started")
            tty.cmd("new-session ../second folder")
            tty.wait("second folder")
            watch(root, "session/new", lambda e: e["params"]["cwd"] == str(root / SECOND))
            tty.cmd("attach data with spaces.txt")
            tty.wait("Queued data with spaces.txt")
            tty.send(b"B draft with spaces")
            tty.wait("B draft with spaces")

            (root / "request-a").touch()
            tty.send(b"\x18b")
            tty.wait("Action required")
            tty.send(b"\x1b[A\r")
            tty.wait("Approve job A")
            tty.send(b"\x1b[B")
            tty.wait("Allow once")
            (root / "replace-question").touch()
            tty.wait("Replacement for A")
            tty.send(b"\r")
            time.sleep(0.1)
            assert not any(e.get("id") == "replacement-a" for e in records(root))
            tty.send(b"\x0e")
            tty.wait("Allow once")
            tty.send(b"\r")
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
            assert sent["params"]["prompt"][0]["text"] == "Edited B draft", sent
            assert sent["params"]["prompt"][1]["uri"] == (root / SECOND / "data with spaces.txt").as_uri(), sent
            (root / "complete-b").touch()
            tty.wait("Job B completed")

            tty.send(b"\x18\x06")
            assert b"Sessions" in tty.wait("Saved workspace")
            tty.send(b"\x07")
            tty.send(b"\x18\x02")
            assert b"Sessions" in tty.wait("Saved workspace")
            (root / "delay-load").touch()
            tty.send(b"\x1b[B\x1b[B\r")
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


def overrides_and_empty(executable):
    with TemporaryDirectory(prefix="mitten-buffer-keys-") as temporary:
        root = Path(temporary).resolve()
        setup(root)
        (root / "mitten" / "keybindings.yml").write_text(
            'bindings:\n  "C-x b": sessions\n  "C-x C-b": ""\n  "C-x t": switch-session\n', encoding="utf-8")
        tty = Terminal(executable, root)
        try:
            tty.wait("Ready")
            tty.send(b"\x18b")
            tty.wait("Sessions · current directory")
            tty.send(b"\x07\x18\x02")
            tty.wait("Unbound key sequence C-x C-b")
            tty.send(b"\x18t")
            tty.wait("Open buffers")
            tty.send(b"\x07\x18k")
            tty.wait("No open sessions")
            watch(root, "session/close")
            tty.close()
        finally:
            tty.cleanup()


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--edit":
        edit(sys.argv[2])
    else:
        shared_tui(sys.argv[1])
        overrides_and_empty(sys.argv[1])
