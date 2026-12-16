"""Scripted ACP agent and external editor for the multi-session PTY scenarios.

Scenarios configure behavior before startup with flag files in the fixture root, and control the timing of specific
requests through ``acp_fixture``.
"""

from collections import deque
import json
import os
from pathlib import Path
import select
import sys

sys.dont_write_bytecode = True
from acp_fixture import AgentFixture, eventually
from acp_mock import send_update

FIRST = "first"
SECOND = "second folder"
SAVED = "saved folder"
LONG_CATALOG_ID = "catalog-kept-" + "0123456789" * 150 + "-unique-end"


def agent():
    root = Path(os.environ["MITTEN_TEST_ROOT"])
    version = int(os.environ.get("MITTEN_TEST_VERSION", "1"))
    mode = os.environ.get("MITTEN_TEST_MODE", "shared")
    ids = {FIRST: "A", SECOND: "B", SAVED: "C"}
    titles = {"A": "First workspace", "B": "Second workspace", "C": "Saved workspace"}
    setup_fixture = (root / "session-settings").exists()
    permission_fixture = (root / "v2-permissions").exists()
    fixture = AgentFixture(root)
    send = fixture.send
    engine = "local"
    sessions = set()
    prompt_a = None
    prompt_b = None
    question_sent = False
    replacement_sent = False
    a_answered = False
    catalog_auth = None
    catalog_url = None
    catalog_question = None
    catalog_signed_in = False
    removed_sessions = set()
    received = b""
    queue = deque()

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
        fixture.record({"method": "mock/finished", "session": session_id})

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
        nonlocal engine
        sessions.add(session)
        if request["method"] in {"session/load", "session/resume"}:
            if not setup_fixture:
                message(session, "Replayed " + session)
            if version == 2:
                send_update(session, "replay_complete")
                send_update(session, "state_update", state="idle")
        result = {"sessionId": session}
        if setup_fixture and request["method"] == "session/new":
            for entry in request["params"].get("configOptions") or []:
                if entry["configId"] == "engine":
                    engine = entry["value"]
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
                if not fixture.receive(request):
                    queue.append(request)
        queue.extend(fixture.released())
        fixture.deliver()
        while queue:
            request = queue.popleft()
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
                elif (root / "catalog-search").exists():
                    if params.get("cursor") == "page-two":
                        reply(request, {"sessions": [{"sessionId": "page-two-id", "cwd": f"{root}/{FIRST}/../{FIRST}/",
                                                      "title": "Local Needle", "updatedAt": "2026-01-01T00:00:00Z"}]})
                    else:
                        entries = [
                            {"sessionId": "catalog-alpha", "cwd": f"{root}/{FIRST}/.//", "title": "Local Alpha",
                             "updatedAt": "2025-01-01T00:00:00Z"},
                            {"sessionId": LONG_CATALOG_ID, "cwd": f"{root}/first alias/", "title": "Local Keeper"},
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
                    reply(request, {"title": titles[params["sessionId"]]})
            elif method == "session/cancel":
                pass
            else:
                raise AssertionError(request)

        if prompt_a and (root / "request-a").exists() and not question_sent:
            question("question-a", "Approve job A")
            question_sent = True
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


def edit(file):
    root = Path(os.environ["MITTEN_TEST_ROOT"])
    assert Path.cwd() == root / SECOND
    draft = Path(file)
    assert draft.read_text() == '@"data with spaces.txt" B draft with spaces'
    (root / "complete-a").touch()
    eventually(lambda: (root / "a-completed").exists())
    draft.write_text("Edited B draft", encoding="utf-8")


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        agent()
    elif sys.argv[1] == "--launch":
        root = Path(os.environ["MITTEN_TEST_ROOT"])
        if sys.argv[2] == "invalid":
            (root / "invalid").touch()
            raise SystemExit(1)
        assert Path.cwd() == root / SECOND
        assert sys.argv[3:] == ["dir=" + str(root / SECOND), "two words; $HOME"]
        assert all(os.isatty(fd) == (sys.argv[2] == "here") for fd in range(3))
        (root / sys.argv[2]).touch()
        if sys.argv[2] == "background":
            eventually(lambda: (root / "release-background").exists())
            raise SystemExit(7)
    else:
        edit(sys.argv[2])
