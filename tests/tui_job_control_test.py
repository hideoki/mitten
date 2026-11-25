import errno
import json
import os
from pathlib import Path
import pty
import shlex
import signal
import socket
import subprocess
import sys
from tempfile import TemporaryDirectory
import termios

sys.dont_write_bytecode = True
from tui_spinner_test import get_output, set_size, wait_for_file


def check_terminal():
    with os.fdopen(os.open("/dev/tty", os.O_RDWR), "rb", buffering=0) as tty:
        fd = tty.fileno()
        assert os.tcgetpgrp(fd) == os.getpgrp()
        termios.tcsetattr(fd, termios.TCSANOW, termios.tcgetattr(fd))


def ssh_fixture():
    try:
        with socket.socket(socket.AF_UNIX) as connection:
            connection.connect(os.environ["SSH_AUTH_SOCK"])
    except ConnectionRefusedError:
        Path("stale-socket").touch()
        # Authentication falls back to an interactive prompt when the agent socket is stale.
        try:
            fd = os.open("/dev/tty", os.O_RDWR)
        except OSError as error:
            assert error.errno in (errno.ENXIO, errno.ENODEV, errno.ENOTTY), error
            Path("ssh-without-terminal").touch()
            return 255
        else:
            try:
                termios.tcsetattr(fd, termios.TCSANOW, termios.tcgetattr(fd))
            finally:
                os.close(fd)
            raise AssertionError("SSH fallback inherited the foreground terminal")
    sys.stdout.buffer.write(b"0000")


def worker():
    def terminate(_signal, _frame):
        Path("worker-terminated").touch()
        sys.exit(0)

    signal.signal(signal.SIGTERM, terminate)
    Path("worker-started").touch()
    signal.pause()


def agent(mode):
    if "--terminal-sign-in" in sys.argv:
        check_terminal()
        Path("signed-in").touch()
        return
    assert os.getsid(0) == os.getpgrp() == os.getpid()
    assert signal.getsignal(signal.SIGTTOU) == signal.SIG_DFL
    assert signal.SIGTTIN not in signal.pthread_sigmask(signal.SIG_BLOCK, set())
    try:
        fd = os.open("/dev/tty", os.O_RDWR)
    except OSError as error:
        assert error.errno in (errno.ENXIO, errno.ENODEV, errno.ENOTTY), error
    else:
        os.close(fd)
        raise AssertionError("ACP agent inherited a controlling terminal")

    Path("agent-pid").write_text(str(os.getpid()), encoding="ascii")
    child = None

    def terminate(_signal, _frame):
        if child is not None:
            assert child.wait() == 0
        Path("agent-terminated").touch()
        sys.exit(0)

    signal.signal(signal.SIGTERM, terminate)
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        response = {"jsonrpc": "2.0", "id": request["id"]}
        if method == "initialize":
            result = {"protocolVersion": 1, "agentCapabilities": {"loadSession": True}}
            if mode == "auth":
                assert request["params"]["clientCapabilities"]["auth"]["terminal"]
                result["authMethods"] = [{
                    "id": "login", "name": "Fixture terminal sign-in",
                    "type": "terminal", "args": ["--terminal-sign-in"],
                }]
        elif method in ("session/new", "session/load"):
            if mode == "auth" and not Path("signed-in").exists():
                response["error"] = {"code": -32000, "message": "Sign in first"}
                print(json.dumps(response), flush=True)
                continue
            if mode == "ssh":
                env = dict(os.environ, GIT_SSH_VARIANT="simple",
                           GIT_SSH_COMMAND=shlex.join([sys.executable, __file__, "--ssh-fixture"]))
                git = subprocess.run(["git", "ls-remote", "origin"], env=env, stderr=subprocess.DEVNULL)
                assert git.returncode == (128 if Path("ssh-without-terminal").exists() else 0), git.returncode
            result = {"sessionId": "job-control"} if method == "session/new" else {}
        elif method == "session/prompt":
            prompt = request["params"]["prompt"][0]["text"]
            if prompt == "stop group":
                # Stop a descendant too, so cleanup must wake the group for its TERM handlers.
                child = subprocess.Popen([sys.executable, __file__, "--worker"])
                wait_for_file("worker-started")
                os.killpg(os.getpgrp(), signal.SIGSTOP)
            elif prompt == "stop agent":
                os.kill(os.getpid(), signal.SIGSTOP)
            else:
                raise AssertionError(prompt)
            result = {"stopReason": "end_turn"}
        else:
            raise AssertionError(method)
        print(json.dumps(dict(response, result=result)), flush=True)


def run_mitten(executable, directory, agent_command, exercise, *, resume=False, env=None):
    child, fd = pty.fork()
    if child == 0:
        os.chdir(directory)
        check_terminal()
        set_size(0, 25, 110)
        # These settings model inherited shell state that should not reach stdio agents.
        signal.signal(signal.SIGTTOU, signal.SIG_IGN)
        signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTTIN})
        command = [executable, "--acp-version", "1"]
        if resume:
            command += ["--resume", "job-control"]
        os.execve(executable, [*command, "--", *agent_command],
                  dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory, **(env or {})))
    try:
        exercise(fd)
        os.write(fd, b"\x18\x03")
        get_output(fd, 4, b"\x1b[?1049l")
    except BaseException:
        os.kill(child, signal.SIGKILL)
        pid_file = Path(directory, "agent-pid")
        if pid_file.exists():
            try:
                os.killpg(int(pid_file.read_text()), signal.SIGKILL)
            except ProcessLookupError:
                pass
        raise
    finally:
        _, status = os.waitpid(child, 0)
        os.close(fd)
    assert status == 0, status


def test_ssh_and_restart(executable):
    with TemporaryDirectory(prefix="mitten-job-control-") as directory:
        root = Path(directory)
        subprocess.run(["git", "init", "-q", directory], check=True)
        subprocess.run(["git", "-C", directory, "remote", "add", "origin", "ssh://git@example.test/repo"], check=True)
        sockpath = root / "auth.sock"
        env = {"SSH_AUTH_SOCK": str(sockpath)}
        command = [sys.executable, __file__, "--agent", "ssh"]
        with socket.socket(socket.AF_UNIX) as server:
            server.bind(str(sockpath))
            server.listen()
            run_mitten(executable, directory, command, lambda fd: get_output(fd, 4, b"Ready"), env=env)

        def exercise(fd):
            get_output(fd, 4, b"Ready")
            assert (root / "stale-socket").is_file()
            assert (root / "ssh-without-terminal").is_file()
            pid = int((root / "agent-pid").read_text())
            os.write(fd, b"stop agent\r")
            get_output(fd, 4, b"Agent stopped by SIGSTOP")
            os.kill(pid, signal.SIGCONT)
            output = get_output(fd, 4, b"Agent continued.")
            if b"Ready" not in output:
                get_output(fd, 4, b"Ready")
            assert int((root / "agent-pid").read_text()) == pid

            os.write(fd, b"stop group\r")
            get_output(fd, 4, b"Agent stopped\x1b[22m")
            assert not (root / "agent-terminated").exists()
            os.write(fd, b"\x1bxrestart-agent\r")
            get_output(fd, 5, b"Ready")
            assert int((root / "agent-pid").read_text()) != pid
            assert (root / "worker-terminated").is_file()
            assert (root / "agent-terminated").is_file()
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                return
            raise AssertionError("The stopped agent was not reaped")

        run_mitten(executable, directory, command, exercise, resume=True, env=env)


def test_terminal_auth(executable):
    with TemporaryDirectory(prefix="mitten-job-control-auth-") as directory:
        shim = Path(directory, "fixture-acp")
        shim.write_text(f"#!{sys.executable}\nimport runpy, sys\n"
                        f"sys.path.insert(0, {str(Path(__file__).parent)!r})\n"
                        f"sys.argv[1:1] = ['--agent', 'auth']\n"
                        f"runpy.run_path({__file__!r}, run_name='__main__')\n", encoding="utf-8")
        shim.chmod(0o700)

        def exercise(fd):
            get_output(fd, 4, b"Sign in first")
            os.write(fd, b"\x1bxauth login\r")
            get_output(fd, 4, b"Run terminal sign-in")
            os.write(fd, b"y")
            get_output(fd, 5, b"Ready")
            assert Path(directory, "signed-in").is_file()

        run_mitten(executable, directory, [str(shim)], exercise)


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent(sys.argv[2])
    elif sys.argv[1] == "--worker":
        worker()
    elif sys.argv[1] == "--ssh-fixture":
        sys.exit(ssh_fixture())
    else:
        (test_terminal_auth if sys.argv[2] == "auth" else test_ssh_and_restart)(sys.argv[1])
