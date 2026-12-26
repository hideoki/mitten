"""Deterministic ACP agent for local TUI checks."""

import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from acp_mock import send, send_update

SCENARIOS = ("message", "activity", "markdown", "permission", "form", "setup", "setup-diagnostic")
SESSION = "tui-check"
# An account quota snapshot with a plan window near its limit and an unavailable extra usage pool.
QUOTA = {"pools": [
    {"poolId": "plan", "label": "Plan usage", "state": "available", "meters": [
        {"meterId": "five_hour", "label": "5-hour limit", "usedPercent": 92, "window": "PT5H", "status": "warning"},
        {"meterId": "seven_day", "label": "Weekly limit", "usedPercent": 41, "window": "P7D", "status": "ok"}]},
    {"poolId": "extra_usage", "label": "Extra usage", "description": "Disabled by your organization",
     "state": "unavailable", "meters": [
        {"meterId": "monthly_cap", "label": "Monthly spend limit", "used": 12.4, "limit": 50, "unit": "USD"}]}]}


def agent(version, scenario):
    def reply(request, result):
        send({"id": request["id"], "result": result})

    def update(update_type, **fields):
        send_update(SESSION, update_type, **fields)

    def message(text, role="agent_message"):
        content = {"type": "text", "text": text}
        if version == 2:
            update(role, messageId=f"{role}-{turn}", content=[content])
        else:
            update(role + "_chunk", content=content)

    def finish(request, text, reason="end_turn"):
        if text:
            message(text)
        if version == 2:
            update("state_update", state="idle", stopReason=reason)
        else:
            reply(request, {"stopReason": reason})

    turn = 0
    pending = None
    setup = scenario in {"setup", "setup-diagnostic"}
    for line in sys.stdin:
        request = json.loads(line)
        method = request.get("method")
        if method == "initialize":
            info = {"name": "TUI fixture", "version": "1"}
            result = {"protocolVersion": version}
            if version == 2:
                result.update(info=info, capabilities={"session": {"title": {}}, "quota": {}})
            else:
                result.update(agentInfo=info, agentCapabilities={"sessionCapabilities": {"title": {}}, "quota": {}})
            if setup:
                if version == 2:
                    result["capabilities"]["session"]["options"] = {}
                else:
                    result["agentCapabilities"]["sessionCapabilities"].update(options={}, list={}, resume={})
            reply(request, result)
        elif method == "session/options" and setup:
            # Leave the session loading its settings.
            if scenario == "setup-diagnostic":
                print("not a JSON-RPC message", flush=True)
        elif method == "session/new":
            result = {"sessionId": SESSION}
            if setup:
                result["configOptions"] = [
                    {"configId" if version == 2 else "id": option, "name": option.title(), "type": "select",
                     "currentValue": "first", "options": [{"value": "first", "name": f"First {option}"},
                                                          {"value": "second", "name": f"Second {option}"}]}
                    for option in ("model", "mode")]
            reply(request, result)
        elif method == "session/set_config_option" and setup:
            send({"id": request["id"], "error": {
                "code": -32602, "message": f"Fixture setting: {request['params']['configId']}"}})
        elif method == "session/list":
            saved = {"sessionId": "no-directory", "title": "Saved without directory"}
            reply(request, {"sessions": [saved] if setup else []})
        elif method == "session/close":
            reply(request, {})
        elif method == "quota/status":
            reply(request, QUOTA)
        elif method == "session/set_title":
            reply(request, {"title": " ".join(request["params"]["title"].split())})
        elif method == "session/prompt":
            turn += 1
            params = request["params"]
            if version == 2:
                update("state_update", state="running")
                update("user_message", messageId=f"user-{turn}", content=params["prompt"])
                reply(request, {"messageId": f"user-{turn}"})
            if scenario in {"permission", "form"}:
                pending = request
                if version == 2:
                    update("state_update", state="requires_action")
                if scenario == "permission":
                    tool = {"toolCallId": f"review-{turn}", "title": "Review fixture operation", "kind": "execute",
                            "rawInput": {"command": "printf fixture", "cwd": str(Path.cwd())}}
                    permission = {"sessionId": SESSION, "options": [
                        {"optionId": "allow", "name": "Allow once", "kind": "allow_once"},
                        {"optionId": "reject", "name": "Reject once", "kind": "reject_once"},
                    ]}
                    if version == 2:
                        permission.update(title=tool["title"], subject={"type": "tool_call", "toolCall": tool})
                    else:
                        permission["toolCall"] = tool
                    send({"id": f"action-{turn}", "method": "session/request_permission", "params": permission})
                else:
                    send({"id": f"action-{turn}", "method": "elicitation/create",
                          "params": {"sessionId": SESSION, "mode": "form", "message": "Review fixture settings",
                                     "requestedSchema": {"type": "object", "required": ["name"], "properties": {
                                         "name": {"type": "string", "title": "Name"},
                                         "target": {"type": "string", "title": "Target", "enum": ["macOS", "Linux"],
                                                    "default": "macOS"},
                                     }}}})
            elif scenario == "activity":
                message("Checking fixture output", role="agent_thought")
                tool = f"check-{turn}"
                update("tool_call_update" if version == 2 else "tool_call",
                       toolCallId=tool, title="Inspect fixture", kind="execute", status="in_progress")
                update("tool_call_update", toolCallId=tool, status="completed", rawOutput={"exitCode": 0})
                finish(request, "Fixture activity complete")
            elif scenario == "markdown":
                finish(request, "# Fixture notes\n\n- **Build** completed\n- Café 世界\n\n"
                                "```cpp\n  int count = 1;\n```")
            else:
                prompt = "\n".join(item["text"] for item in params["prompt"] if item.get("type") == "text")
                finish(request, f"Fixture reply: {prompt}")
        elif method == "session/cancel":
            if pending is not None:
                if version == 2:
                    send({"method": "$/cancel_request", "params": {"requestId": f"action-{turn}"}})
                finish(pending, "", reason="cancelled")
                pending = None
        elif not method and pending is not None and request.get("id") == f"action-{turn}":
            result = request.get("result", {})
            if scenario == "permission":
                answer = result.get("outcome", {}).get("optionId", "cancelled")
                text = f"Fixture permission: {answer}"
            else:
                action = result.get("action", "cancelled")
                content = result.get("content", {})
                text = f"Fixture form: {action}"
                if action == "accept":
                    text += f" ({content.get('name')}, {content.get('target')})"
            finish(pending, text)
            pending = None
        elif "id" in request and method:
            send({"id": request["id"], "error": {"code": -32601, "message": "Method not implemented by fixture"}})


if __name__ == "__main__":
    agent(int(sys.argv[1]), sys.argv[2])
