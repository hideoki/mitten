import errno
import json
import os
from pathlib import Path
import pty
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory
import termios
import time

sys.dont_write_bytecode = True
from pty_support import begin_session
from pty_support import ENTER_SCREEN, LEAVE_SCREEN, READY, get_output, set_size, wait_for_file


def check_terminal():
    with os.fdopen(os.open("/dev/tty", os.O_RDWR), "rb", buffering=0) as tty:
        fd = tty.fileno()
        assert os.tcgetpgrp(fd) == os.getpgrp()
        termios.tcsetattr(fd, termios.TCSANOW, termios.tcgetattr(fd))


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


def run_mitten(executable, directory, agent_command, exercise, *, resume=False, sign_in=False):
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
                  dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory))
    try:
        if not resume:
            begin_session(fd, confirm=not sign_in)
        exercise(fd)
        os.write(fd, b"\x18\x03")
        get_output(fd, 4, LEAVE_SCREEN)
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


def test_restart(executable):
    with TemporaryDirectory(prefix="mitten-job-control-") as directory:
        root = Path(directory)
        command = [sys.executable, __file__, "--agent", "restart"]
        run_mitten(executable, directory, command, lambda fd: get_output(fd, 4, READY))

        def exercise(fd):
            get_output(fd, 4, READY)
            pid = int((root / "agent-pid").read_text())
            os.write(fd, b"stop agent\r")
            get_output(fd, 4, b"Agent stopped by SIGSTOP")
            os.kill(pid, signal.SIGCONT)
            output = get_output(fd, 4, b"Agent continued.")
            if not READY.search(output):
                get_output(fd, 4, READY)
            assert int((root / "agent-pid").read_text()) == pid

            os.write(fd, b"stop group\r")
            get_output(fd, 4, b"Agent stopped\x1b[22m")
            assert not (root / "agent-terminated").exists()
            os.write(fd, b"\x1bxrestart-agent\r")
            get_output(fd, 5, READY)
            assert int((root / "agent-pid").read_text()) != pid
            # The manager reaps the retired group off its executor, so termination can follow the new session.
            wait_for_file(root / "worker-terminated")
            wait_for_file(root / "agent-terminated")
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    return
                time.sleep(0.01)
            raise AssertionError("The stopped agent was not reaped")

        run_mitten(executable, directory, command, exercise, resume=True)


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
            get_output(fd, 5, READY)
            assert Path(directory, "signed-in").is_file()
            os.write(fd, b"\r")
            os.write(fd, b"\x1bxauth login\r")
            review = get_output(fd, 4, b"Run terminal sign-in")
            assert "━━".encode() in review.rsplit(b"\0", 2)[-2], review
            os.write(fd, b"n")
            get_output(fd, 4, READY)

        run_mitten(executable, directory, [str(shim)], exercise, sign_in=True)


def test_background_start(executable):
    for tostop in (False, True):
        with TemporaryDirectory(prefix="mitten-background-") as directory:
            pid, fd = pty.fork()
            if pid == 0:
                os.chdir(directory)
                check_terminal()
                signal.signal(signal.SIGTTOU, signal.SIG_DFL)
                signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTTOU})
                terminal = termios.tcgetattr(0)
                terminal[3] &= ~termios.TOSTOP
                if tostop:
                    terminal[3] |= termios.TOSTOP
                termios.tcsetattr(0, termios.TCSANOW, terminal)
                command = [executable, "--acp-version", "1", "--", sys.executable, __file__, "--agent", "restart"]
                env = dict(os.environ, TERM="xterm-256color", XDG_CONFIG_HOME=directory)
                job = os.posix_spawn(executable, command, env, setpgroup=0)
                _, status = os.waitpid(job, os.WUNTRACED)
                if os.WIFSTOPPED(status):
                    os.kill(job, signal.SIGKILL)
                    os.waitpid(job, 0)
                    raise AssertionError(f"Mitten stopped with {signal.Signals(os.WSTOPSIG(status)).name}")
                assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 1, status
                assert termios.tcgetattr(0) == terminal
                assert not Path("agent-pid").exists(), "Mitten launched the agent in the background"
                sys.exit(0)
            try:
                output = get_output(fd, 4)
                _, status = os.waitpid(pid, 0)
            finally:
                os.close(fd)
            assert status == 0, output
            assert b"mitten requires the terminal foreground" in output, output
            assert ENTER_SCREEN not in output, output


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent(sys.argv[2])
    elif sys.argv[1] == "--worker":
        worker()
    else:
        tests = {"auth": test_terminal_auth, "background": test_background_start, "restart": test_restart}
        tests[sys.argv[2]](sys.argv[1])
