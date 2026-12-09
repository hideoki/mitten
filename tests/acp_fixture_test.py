"""Checks for the request holds, deliveries, and event checkpoints in acp_fixture."""

from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import traceback
import unittest
from unittest import mock

sys.dont_write_bytecode = True
from acp_fixture import AgentFixture, Fixture


def request(request_id, method, params=None):
    return {"jsonrpc": "2.0", "id": request_id, "method": method, "params": params if params is not None else {}}


def in_child(action):
    """Run ``action`` in a forked process so that the fixture sees a different agent pid. Fail if it fails."""
    pid = os.fork()
    if pid == 0:
        status = 1
        try:
            with redirect_stdout(io.StringIO()):
                action()
            status = 0
        except BaseException:
            traceback.print_exc()
        finally:
            sys.stderr.flush()
            os._exit(status)
    _, status = os.waitpid(pid, 0)
    assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, f"Child {pid} failed with status {status}"
    return pid


class AcpFixtureTest(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory(prefix="mitten-acp-fixture-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.fixture = Fixture(self.root)
        self.agent = AgentFixture(self.root)

    def answer(self):
        """Release holds as the agent loop does and return the requests left for normal handling and the output."""
        output = io.StringIO()
        with redirect_stdout(output):
            ready = self.agent.released()
        return ready, [json.loads(line) for line in output.getvalue().splitlines()]

    def test_hold_claims_only_the_matching_request(self):
        hold = self.fixture.hold("switcher", "session/list", params={})
        self.assertFalse(self.agent.receive(request(1, "session/list", {"cwd": "/work"})))
        self.assertFalse(self.agent.receive(request(2, "session/new", {})))
        self.assertTrue(self.agent.receive(request(3, "session/list", {})))
        self.assertFalse(self.agent.receive(request(4, "session/list", {})))
        received = hold.received()
        self.assertEqual((received["id"], received["pid"]), (3, os.getpid()))

        hold.release()
        ready, output = self.answer()
        self.assertEqual([message["id"] for message in ready], [3])
        self.assertEqual(output, [])
        self.assertEqual([event["id"] for event in self.fixture.select(method="session/list")], [1, 3, 4])

    def test_match_by_session_parameter_subset_and_process(self):
        other = in_child(lambda: None)
        by_session = self.fixture.hold("close-a", "session/close", session="A")
        by_subset = self.fixture.hold("load-c", "session/load", params_include={"sessionId": "C"})
        self.fixture.hold("child-new", "session/new", pid=other)
        self.assertFalse(self.agent.receive(request(1, "session/close", {"sessionId": "B"})))
        self.assertTrue(self.agent.receive(request(2, "session/close", {"sessionId": "A"})))
        self.assertTrue(self.agent.receive(request(3, "session/load", {"sessionId": "C", "cwd": "/saved"})))
        self.assertFalse(self.agent.receive(request(4, "session/new", {"cwd": "/work"})))
        self.assertEqual(by_session.received()["id"], 2)
        self.assertEqual(by_subset.received()["id"], 3)
        self.fixture.expect_none(event="held", hold="child-new")

    def test_one_process_claims_a_hold(self):
        hold = self.fixture.hold("initialize", "initialize")
        child = in_child(lambda: AgentFixture(self.root).receive(request(0, "initialize")))
        self.assertFalse(self.agent.receive(request(0, "initialize")))
        self.assertEqual(hold.received()["pid"], child)
        self.fixture.expect_count(1, event="held")

    def test_release_with_reply_and_completion(self):
        hold = self.fixture.hold("close", "session/close")
        self.agent.receive(request(7, "session/close", {"sessionId": "A"}))
        with self.assertRaisesRegex(AssertionError, "event='replied'"):
            hold.replied(timeout=0.05)

        hold.release(error={"code": -32603, "message": "Close refused"})
        ready, output = self.answer()
        self.assertEqual(ready, [])
        self.assertEqual(output, [{"jsonrpc": "2.0", "id": 7,
                                   "error": {"code": -32603, "message": "Close refused"}}])
        replied = hold.replied()
        self.assertEqual((replied["request"], replied["error"]), (7, -32603))
        self.assertEqual([event["event"] for event in self.fixture.all()[1:]], ["held", "released", "replied"])

    def test_checkpoints_scope_assertions(self):
        self.agent.receive(request(1, "initialize"))
        start = self.fixture.mark()
        self.fixture.expect_none(start, method="initialize")
        self.agent.receive(request(2, "initialize"))
        self.assertEqual(self.fixture.wait(start, method="initialize")["id"], 2)
        self.fixture.expect_count(2, method="initialize")
        with self.assertRaises(AssertionError) as failure:
            self.fixture.expect_none(start, method="initialize")
        message = str(failure.exception)
        self.assertIn("since #1: [1]", message)
        self.assertLess(message.index("#0 pid"), message.index("-- since #1 --"), message)
        self.assertLess(message.index("-- since #1 --"), message.index("#1 pid"), message)

    def test_wait_failure_reports_recent_events(self):
        self.agent.receive(request(1, "session/list", {"cwd": "/work"}))
        with self.assertRaises(AssertionError) as failure:
            self.fixture.wait(method="session/list", params={}, timeout=0.05)
        message = str(failure.exception)
        self.assertIn("event(method='session/list', params={})", message)
        self.assertIn('session/list id=1 {"cwd": "/work"}', message)

    def test_delivery_goes_to_one_process_in_order(self):
        first = {"jsonrpc": "2.0", "id": "first", "method": "session/request_permission", "params": {}}
        second = {"jsonrpc": "2.0", "method": "$/cancel_request", "params": {"requestId": "first"}}
        self.fixture.deliver(first)
        self.fixture.deliver(second)
        self.fixture.deliver(first, pid=-1)
        output = io.StringIO()
        with redirect_stdout(output):
            self.agent.deliver()
            self.agent.deliver()
        self.assertEqual([json.loads(line) for line in output.getvalue().splitlines()], [first, second])
        in_child(lambda: AgentFixture(self.root).deliver())
        self.assertEqual(len(self.fixture.select(event="delivered")), 2)

    def test_delivery_claimed_after_listing_is_skipped(self):
        message = {"jsonrpc": "2.0", "method": "$/cancel_request", "params": {"requestId": "first"}}
        self.fixture.deliver(message)
        listed = sorted(self.agent.control.glob("*.deliver"))
        # Another agent process claims the delivery after this one has listed it but before it reads the file.
        claimant = in_child(lambda: AgentFixture(self.root).deliver())
        output = io.StringIO()
        with mock.patch.object(Path, "glob", return_value=iter(listed)), redirect_stdout(output):
            self.agent.deliver()
        self.assertEqual(output.getvalue(), "")
        self.assertEqual([event["pid"] for event in self.fixture.select(event="delivered")], [claimant])


if __name__ == "__main__":
    unittest.main()
