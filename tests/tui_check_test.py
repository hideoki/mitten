"""Focused decoder and live PTY checks for tools/tui_check.py."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from tui_check_terminal import Screen, TerminalStream


class DecoderTest(unittest.TestCase):
    def test_incremental_redraw(self):
        screen = Screen(4, 16)
        stream = TerminalStream(screen)

        def feed(data):
            for byte in data:
                stream.feed(bytes([byte]))

        feed(b"shell\x1b[?1049h\x1bP$q q\x1b\\\x1b]12;#ffffff\x1b\\\x1b[?2026h")
        feed("Café 世界".encode())
        self.assertTrue(screen.synchronized)
        feed(b"\x1b[2;4H\x1b[7mChoice\x1b[27m\x1b[?25l\x1b[?2026l\0")
        self.assertFalse(screen.synchronized)
        self.assertEqual(screen.frames, 1)
        self.assertEqual(screen.text(), "Café 世界\n   Choice\n\n")
        self.assertEqual((screen.cursor.y, screen.cursor.x, screen.cursor.hidden), (1, 9, True))
        self.assertTrue(screen.highlighted("Choice"))
        self.assertFalse(screen.highlighted("Café"))

        feed(b"\x1b[?2026h\x1b7\x1b[2;4H\x1b[Knew\x1b8\x1b[?2026l")
        self.assertEqual(screen.text(), "Café 世界\n   new\n\n")
        self.assertEqual(screen.frames, 1)
        self.assertEqual((screen.cursor.y, screen.cursor.x), (1, 9))
        self.assertFalse(screen.highlighted("Choice"))

        screen.resize(lines=6, columns=10)
        feed(b"\x1b[6;1Hbottom")
        self.assertEqual(screen.text().splitlines()[-1], "bottom")
        feed(b"\x1b[?1049l")
        self.assertEqual(screen.text().strip(), "shell")


class ReadyTest(unittest.TestCase):
    def test_ready_needs_complete_redraw_and_blank_echo_start(self):
        # ready() only checks that a redraw finished and the last row starts blank. On a very small screen such as
        # two rows, the welcome title can satisfy that before the session is ready. Use a taller screen for checks.
        screen = Screen(1, 16)
        stream = TerminalStream(screen)
        self.assertFalse(screen.ready())
        stream.feed(b"\x1b[?2026h\x1b[?25lRunning\x1b[?2026l")
        self.assertFalse(screen.ready())
        stream.feed(b"\x1b[?2026h\x1b[?25l\x1b[1;1H\x1b[K    1s")
        self.assertFalse(screen.ready())
        stream.feed(b"\x1b[?2026l")
        self.assertTrue(screen.ready())


class InteractionTest(unittest.TestCase):
    def command(self, scenario, version=2):
        return [sys.executable, str(TOOLS / "tui_check.py"), MITTEN, "--scenario", scenario,
                "--acp-version", str(version), "--timeout", "4"]

    def play(self, scenario, commands, version=2, *, rows=27):
        with tempfile.TemporaryDirectory(prefix="mitten-check-test-") as directory:
            raw = Path(directory, "raw")
            command = self.command(scenario, version) + ["--rows", str(rows), "--raw-log", str(raw)]
            result = subprocess.run(command, input=commands, capture_output=True, text=True, timeout=12)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            self.assertNotIn("\x1b", result.stdout)
            data = raw.read_bytes()
            self.assertIn(b"\x1b[?1049h", data)
            self.assertIn(b"\x1b[?1049l", data)
            return result.stdout

    def test_starts_in_single_row(self):
        result = self.play("message", """resize 22 85
send Probe
key enter
wait Fixture reply: Probe
screen
stop
""", rows=1)
        self.assertIn("Fixture reply: Probe", result)

    def test_interaction_frame(self):
        result = self.play("permission", """send Inspect permissions
key enter
wait Review fixture operation
screen
stop
""")
        self.assertIn("╭ Permission request · Waiting for your response ", result)
        self.assertEqual(result.count("Permission request · Waiting"), 1)

    def test_permission_navigation(self):
        for version in (1, 2):
            with self.subTest(version=version):
                result = self.play("permission", """send Inspect permissions
key enter
wait Review fixture operation
key down
wait-highlight Allow once
key down
wait-highlight Reject once
key enter
wait Fixture permission: reject
resize 22 85
screen
cursor
cell 1 1
stop
""", version)
                *rows, cursor, cell = result.splitlines()
                self.assertEqual(len(rows), 22)
                self.assertIn("Fixture permission: reject", "\n".join(rows))
                self.assertNotIn("Review fixture operation", "\n".join(rows))
                self.assertLessEqual(json.loads(cursor)["column"], 85)
                self.assertIn("reverse", json.loads(cell))

    def test_form(self):
        result = self.play("form", """send Set target
key enter
wait Review fixture settings
send Café
wait Café
key tab down
wait (*) Linux
key C-p
wait (*) macOS
key C-n
wait (*) Linux
key C-p
wait (*) macOS
send 　
wait-highlight > Submit answer
key enter
wait Fixture form: accept (Café, macOS)
screen
stop
""")
        self.assertIn("Elicitation · Answered", result)
        self.assertNotIn("Review fixture settings", result)

    def test_transcript_scenarios(self):
        replies = {"message": "Fixture reply: café 世界", "activity": "Fixture activity complete",
                   "markdown": "int count = 1;"}
        for scenario, marker in replies.items():
            with self.subTest(scenario=scenario):
                result = self.play(scenario, f"send café 世界\nkey enter\nwait {marker}\nscreen\n")
                self.assertIn(marker, result)
                if scenario == "markdown":
                    self.assertIn("Café 世界", result)
                if scenario == "activity":
                    self.assertIn("Inspect fixture", result)
                    self.assertIn("Checking fixture output", result)

    def test_timeout_cleans_up_and_keeps_log(self):
        with tempfile.TemporaryDirectory(prefix="mitten-check-test-") as directory:
            env = dict(os.environ, TMPDIR=directory)
            result = subprocess.run(self.command("permission"),
                                    input="send Inspect cleanup\nkey enter\nwait Review fixture operation\n"
                                          "wait missing fixture marker\n",
                                    capture_output=True, text=True, env=env, timeout=12)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("timed out waiting for 'missing fixture marker'", result.stderr)
            log, = Path(directory).glob("mitten-pty-*.log")
            self.assertIn(str(log), result.stderr)
            self.assertIn(b"\x1b[?1049l", log.read_bytes())
            self.assertFalse(list(Path(directory).glob("mitten-tui-check-*")))


if __name__ == "__main__":
    MITTEN = sys.argv.pop(1)
    unittest.main()
