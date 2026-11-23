import json
import os
from pathlib import Path
import pty
import re
import signal
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from tui_spinner_test import get_output, set_size


def agent():
    prompts = []
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        if method == "initialize":
            result = {"protocolVersion": 1}
        elif method == "session/new":
            result = {"sessionId": "keybindings-test"}
        elif method == "session/prompt":
            prompt = request["params"]["prompt"]
            prompts.append("".join(part["text"] for part in prompt))
            Path("prompts.json").write_text(json.dumps(prompts), encoding="utf-8")
            reply = f"Received prompt {len(prompts)}"
            if prompts[-1] == "scroll fixture":
                reply += "\n" + "\n".join(f"scroll-marker-{i:03}" for i in range(60))
            update = {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": reply}}
            print(json.dumps({"jsonrpc": "2.0", "method": "session/update",
                              "params": {"sessionId": "keybindings-test", "update": update}}))
            result = {"stopReason": "end_turn"}
        else:
            raise AssertionError(method)
        print(json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": result}), flush=True)


def test(executable):
    with TemporaryDirectory(prefix="mitten-keybindings-") as directory:
        child, fd = pty.fork()
        if child == 0:
            os.chdir(directory)
            set_size(0, 25, 108)
            command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent"]
            os.execve(executable, command, dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory))

        def send(keys, marker):
            os.write(fd, keys)
            return get_output(fd, 4, marker)

        def submitted(expected):
            assert json.loads(Path(directory, "prompts.json").read_text(encoding="utf-8")) == expected

        try:
            get_output(fd, 4, b"Ready")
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

            send(b"\x1bx", b"Local command")
            send(b"help\n", b"help")
            send(b"\r", b"Local commands (M-x)")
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
            send(b"\x18\x03", b"\x1b[?1049l")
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
