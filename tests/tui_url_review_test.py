"""Framed URL elicitation: explicit consent only after every row was reviewed, then one accept response."""

import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import time

sys.dont_write_bytecode = True
from pty_support import begin_session
from pty_support import LEAVE_SCREEN, TerminalOutput, get_output, mitten_pty

URL = "https://example.test/approve?request=1"
PAGE_DOWN = b"\x1b[6~"


def agent():
    def send(message):
        print(json.dumps({"jsonrpc": "2.0", **message}), flush=True)

    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        if method is None:
            with open("responses.jsonl", "a", encoding="utf-8") as responses:
                responses.write(json.dumps(request) + "\n")
        elif method == "initialize":
            send({"id": request["id"], "result": {"protocolVersion": 2, "info": {"name": "fixture", "version": "2"},
                                                  "capabilities": {"session": {}}}})
        elif method == "session/list":
            send({"id": request["id"], "result": {"sessions": []}})
        elif method == "session/new":
            send({"id": request["id"], "result": {"sessionId": "url-test"}})
            # More rows than the framed content area holds at 80x24, so the request needs scrolling.
            message = "\n".join(f"Review row {number}" for number in range(40))
            send({"id": "url-1", "method": "elicitation/create",
                  "params": {"sessionId": "url-test", "mode": "url", "message": message,
                             "elicitationId": "approval", "url": URL}})


def opener(record, *args):
    Path(record).write_text(json.dumps(args), encoding="utf-8")


def responses(root):
    path = root / "responses.jsonl"
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()] if path.exists() else []


def test(executable):
    with TemporaryDirectory(prefix="mitten-url-review-") as directory:
        root = Path(directory).resolve()
        config = root / "mitten"
        config.mkdir()
        argv = json.dumps([sys.executable, os.path.abspath(__file__), "--open", str(root / "opened.json")])
        (config / "config.yml").write_text(f"open-url-cmnd: {argv}\n", encoding="utf-8")
        command = [executable, "--acp-version", "2", "--no-prompt-history", "--", sys.executable, os.path.abspath(__file__), "--agent"]
        with mitten_pty(command, cwd=directory, size=(24, 80), XDG_STATE_HOME=str(root / "state")) as fd:
            begin_session(fd, confirm=False)
            terminal = TerminalOutput(fd)
            terminal.read_through(b"\0", time.monotonic() + 4, after=b"PgDn review URL")

            # The rows below the first page have not been shown, so consent must not open the URL.
            os.write(fd, b"o")
            terminal.read_through(b"\0", time.monotonic() + 4)
            assert not (root / "opened.json").exists() and not responses(root)

            for _ in range(20):
                os.write(fd, PAGE_DOWN)
                try:
                    terminal.read_through(b"\0", time.monotonic() + 0.5, after=b"o open in browser")
                    break
                except AssertionError:
                    continue
            else:
                raise AssertionError("The URL review never completed")
            assert not (root / "opened.json").exists() and not responses(root)

            os.write(fd, b"o")
            terminal.wait_for_file(root / "opened.json")
            assert json.loads((root / "opened.json").read_text()) == [URL]
            terminal.wait_for_file(root / "responses.jsonl")
            time.sleep(0.2)  # A duplicate answer would arrive within this window.
            assert [r["id"] for r in responses(root)] == ["url-1"]
            assert responses(root)[0]["result"]["action"] == "accept", responses(root)

            os.write(fd, b"\x18\x03")
            get_output(fd, 4, LEAVE_SCREEN)


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--open":
        opener(*sys.argv[2:])
    else:
        test(sys.argv[1])
