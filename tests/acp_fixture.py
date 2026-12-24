"""Deterministic request control and event recording for the scripted ACP agents.

A scenario and the agent processes it starts share a fixture root directory. Each agent appends what it receives
and what it does to ``events.jsonl``. The scenario reads that log with ``Fixture`` and uses checkpoints to scope its
assertions. It controls specific requests through files in ``fixture-control``:

- ``Fixture.hold`` holds the first request that matches a method and optional parameters, session, or process.
  The agent records the request when it arrives, then records that it is held. It handles the request only after
  ``Hold.release``, either with its normal behavior or with the result or error given to the release. Each hold
  claims at most one request across all agent processes.
- ``Fixture.deliver`` asks one agent process to send messages, such as agent-initiated requests.

Events keep the incoming message with the agent's ``pid``. Fixture events add an ``event`` key: ``held``,
``released``, ``replied``, and ``delivered``. ``replied`` marks the completion of the agent's response, as opposed to
receipt of the request. Reads add ``seq``, the event's position in the log, which checkpoints compare against.
"""

import json
import os
from pathlib import Path
import time

from acp_mock import send as send_message

EVENTS = "events.jsonl"
CONTROL = "fixture-control"
TIMEOUT = 5


def eventually(check, seconds=TIMEOUT, describe="the mock agent"):
    deadline = time.monotonic() + seconds
    while True:
        if result := check():
            return result
        if time.monotonic() >= deadline:
            raise AssertionError(f"Timed out waiting for {describe() if callable(describe) else describe}")
        time.sleep(0.01)


def write_atomically(path, value):
    pending = path.with_name(path.name + ".tmp")
    pending.write_text(json.dumps(value), encoding="utf-8")
    pending.rename(path)


def matches(message, spec):
    """Match ``params`` exactly, ``params_include`` as a subset, ``session`` against ``params.sessionId``, and any
    other key by equality."""
    params = message.get("params")
    for key, expected in spec.items():
        if key == "params_include":
            if not isinstance(params, dict) or any(params.get(name) != value for name, value in expected.items()):
                return False
        elif key == "session":
            if not isinstance(params, dict) or params.get("sessionId") != expected:
                return False
        elif message.get(key) != expected:
            return False
    return True


def describe(spec, since=0):
    terms = ", ".join(f"{key}={value!r}" for key, value in spec.items())
    return f"event({terms})" + (f" since #{since}" if since else "")


def summarize(event):
    pid = event.get("pid")
    kind = event.get("event")
    if kind == "held":
        message = event["message"]
        return f"pid {pid} held {message['method']} id={message['id']!r} as {event['hold']!r}"
    if kind in {"released", "replied"}:
        error = f" error {event['error']}" if "error" in event else ""
        return f"pid {pid} {kind} id={event['request']!r}{error}"
    if kind == "delivered":
        return f"pid {pid} delivered {event['methods']}"
    if "method" not in event:
        return f"pid {pid} response id={event.get('id')!r} {json.dumps(event.get('result', event.get('error')))}"
    text = f"pid {pid} {event['method']}"
    if "id" in event:
        text += f" id={event['id']!r}"
    params = event.get("params")
    if isinstance(params, dict):
        text += " " + json.dumps(params, sort_keys=True)[:160]
    return text


class AgentFixture:
    """Agent side: record traffic, hold matching requests, and send requested messages."""

    def __init__(self, root):
        self.root = Path(root)
        self.control = self.root / CONTROL
        self.held = {}

    def record(self, entry):
        data = json.dumps({"pid": os.getpid(), **entry}).encode() + b"\n"
        descriptor = os.open(self.root / EVENTS, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
        try:
            os.write(descriptor, data)
        finally:
            os.close(descriptor)

    def send(self, message):
        send_message(message)
        if "id" in message and "method" not in message:
            completion = {"event": "replied", "request": message["id"]}
            if "error" in message:
                completion["error"] = message["error"]["code"]
            self.record(completion)

    def receive(self, message):
        """Record an incoming message. Return True when a hold claims it; ``released`` returns it later."""
        self.record(message)
        if "method" not in message or "id" not in message or not self.control.is_dir():
            return False
        for path in sorted(self.control.glob("*.hold")):
            if not matches({**message, "pid": os.getpid()}, json.loads(path.read_text(encoding="utf-8"))):
                continue
            try:
                # Agent processes run concurrently: the claim file gives a hold to exactly one request.
                os.close(os.open(path.with_suffix(".claimed"), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600))
            except FileExistsError:
                continue
            self.held[path.stem] = message
            self.record({"event": "held", "hold": path.stem, "message": message})
            return True
        return False

    def released(self):
        """Answer released holds that carry a reply. Return the other released requests for normal handling."""
        ready = []
        for name, request in list(self.held.items()):
            path = self.control / f"{name}.release"
            if not path.exists():
                continue
            reply = json.loads(path.read_text(encoding="utf-8"))
            del self.held[name]
            self.record({"event": "released", "hold": name, "request": request["id"]})
            if reply:
                self.send({"id": request["id"], **reply})
            else:
                ready.append(request)
        return ready

    def deliver(self):
        """Send the messages of each pending delivery addressed to any process or to this one."""
        if not self.control.is_dir():
            return
        for path in sorted(self.control.glob("*.deliver")):
            # Another agent process can claim a delivery between the listing, the read, and the rename. The rename
            # is the claim, so a delivery that disappears at either step belongs to that process.
            try:
                delivery = json.loads(path.read_text(encoding="utf-8"))
                if delivery["pid"] not in {None, os.getpid()}:
                    continue
                path.rename(path.with_suffix(".delivered"))
            except FileNotFoundError:
                continue
            for message in delivery["messages"]:
                send_message(message)
            self.record({"event": "delivered", "delivery": path.stem,
                         "methods": [message.get("method") for message in delivery["messages"]]})


class Hold:
    def __init__(self, fixture, name):
        self.fixture = fixture
        self.name = name
        self.event = None

    def received(self, timeout=TIMEOUT):
        """Wait until this hold claims a request. Return the request with the agent's pid and the event seq."""
        if self.event is None:
            self.event = self.fixture.wait(event="held", hold=self.name, timeout=timeout)
        return {**self.event["message"], "pid": self.event["pid"], "seq": self.event["seq"]}

    def release(self, *, result=None, error=None):
        """Let the agent handle the held request normally, or answer it with ``result`` or ``error``."""
        assert result is None or error is None
        self.received()
        reply = {"result": result} if result is not None else {"error": error} if error is not None else {}
        write_atomically(self.fixture.control / f"{self.name}.release", reply)

    def replied(self, timeout=TIMEOUT):
        """Wait until the agent has sent its response to the held request."""
        request = self.received()
        return self.fixture.wait(since=request["seq"], timeout=timeout, event="replied", request=request["id"],
                                 pid=request["pid"])


class Fixture:
    """Scenario side: read agent events, scope assertions with checkpoints, and control requests."""

    def __init__(self, root):
        self.root = Path(root)
        self.control = self.root / CONTROL
        self.deliveries = 0

    def all(self):
        try:
            data = (self.root / EVENTS).read_text(encoding="utf-8")
        except FileNotFoundError:
            return []
        # Ignore a trailing line that an agent is still writing.
        return [{**json.loads(line), "seq": index} for index, line in enumerate(data.split("\n")[:-1])]

    def mark(self):
        """Return a checkpoint. Pass it as ``since`` to consider only events recorded after this call."""
        return len(self.all())

    def select(self, since=0, *, where=None, **spec):
        """Return matching events. Without ``event`` in ``spec``, only agent traffic and agent records match."""
        spec.setdefault("event", None)
        return [event for event in self.all()[since:] if matches(event, spec) and (where is None or where(event))]

    def wait(self, since=0, *, timeout=TIMEOUT, where=None, **spec):
        def failure():
            return f"{describe(spec, since)}\n{self.summary(since)}"
        return eventually(lambda: next(iter(self.select(since, where=where, **spec)), None), timeout, failure)

    def expect_none(self, since=0, *, where=None, **spec):
        """Assert that no matching event is recorded now. This does not wait: reach an endpoint that proves the
        events in question would already be recorded first."""
        found = self.select(since, where=where, **spec)
        assert not found, f"Unexpected {describe(spec, since)}: {[event['seq'] for event in found]}\n" \
                          f"{self.summary(since)}"

    def expect_count(self, count, since=0, *, where=None, **spec):
        """Assert the number of matching events recorded now. Like ``expect_none``, this does not wait."""
        found = self.select(since, where=where, **spec)
        assert len(found) == count, f"Expected {count} of {describe(spec, since)}, found " \
                                    f"{[event['seq'] for event in found]}\n{self.summary(since)}"
        return found

    def summary(self, since=0, limit=40):
        """Describe the most recent events. Keep those before the checkpoint ``since`` as context, marked off."""
        events = self.all()
        start = max(0, len(events) - limit)
        lines = [f"({start} earlier events omitted)"] if start else []
        for event in events[start:]:
            if since and event["seq"] == since:
                lines.append(f"-- since #{since} --")
            lines.append(f"#{event['seq']} {summarize(event)}")
        if since and since >= len(events):
            lines.append(f"-- since #{since}: no events --")
        return "Fixture events:\n" + ("\n".join(lines) if lines else "(none)")

    def hold(self, name, method, **spec):
        """Hold the next request of ``method`` that matches ``spec`` (see ``matches``)."""
        self.control.mkdir(exist_ok=True)
        path = self.control / f"{name}.hold"
        assert not path.exists(), f"Hold {name!r} already exists"
        write_atomically(path, {"method": method, **spec})
        return Hold(self, name)

    def deliver(self, *messages, pid=None):
        """Ask one agent process, or the process ``pid``, to send ``messages`` in order."""
        self.control.mkdir(exist_ok=True)
        self.deliveries += 1
        write_atomically(self.control / f"{time.time_ns():020d}-{self.deliveries:04d}.deliver",
                         {"pid": pid, "messages": list(messages)})
