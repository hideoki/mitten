import json
import os
from pathlib import Path
import pty
import signal
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from tui_spinner_test import get_output, set_size, wait_for_file


WEB_URL = "https://example.test/docs?q=a%20b&view=full#usage"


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

    mode = os.environ["MITTEN_TEST_EXTERNAL"]
    show_link = mode in ("pager", "browser")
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
            text = "Open [fixture](fixture.txt)."
            if mode == "browser":
                text += f" See [browser docs]({WEB_URL})."
            chunk("agent_message_chunk", text)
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
    if mode == "browser":
        assert file == WEB_URL, file
        Path("browser-open").touch()
        return
    Path("external-open").touch()
    wait_for_file("agent-finished")
    if mode == "editor":
        Path(file).write_text("Edited while streaming", encoding="utf-8")
    else:
        assert Path(file).name == "fixture.txt"


def test(executable, mode):
    with TemporaryDirectory(prefix="mitten-editor-") as directory:
        config = Path(directory, "mitten")
        config.mkdir()
        argv = json.dumps([sys.executable, __file__, "--external", mode])
        key = "open-url-cmnd" if mode == "browser" else mode
        (config / "config.yml").write_text(f"{key}: {argv}\n", encoding="utf-8")
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 22, 89)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            env = dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory, MITTEN_TEST_EXTERNAL=mode)
            os.execve(executable, command, env)
        try:
            get_output(fd, 4, b"Ready")
            if mode in ("pager", "browser"):
                os.write(fd, b"show link\r")
                get_output(fd, 4, b"Open [fixture](fixture.txt).")
            if mode == "browser":
                os.write(fd, b"\x18l")
                get_output(fd, 4, WEB_URL.encode())
                assert not Path(directory, "browser-open").exists()
                os.write(fd, b"\x1b[B\r")
                wait_for_file(Path(directory, "browser-open"))
                os.write(fd, b"\x07")
                get_output(fd, 4, b"Open [fixture](fixture.txt).")
            else:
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
    else:
        test(*sys.argv[1:])
