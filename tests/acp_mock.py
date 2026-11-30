"""JSON-RPC output helpers for the scripted ACP agents."""

import json


def send(message, *, flush=True):
    print(json.dumps({"jsonrpc": "2.0", **message}), flush=flush)


def send_update(session_id, update_type, *, flush=True, **fields):
    send({"method": "session/update", "params": {"sessionId": session_id,
                                                "update": {"sessionUpdate": update_type, **fields}}}, flush=flush)
