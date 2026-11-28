#!/usr/bin/env python3
"""Test MCP framing, lifecycle and real tmux data using the pipe-only driver."""
import json
import os
from pathlib import Path
import select
import subprocess
import threading
import time

DRIVER = str(Path(os.environ.get("MCP_TEST_DRIVER", "regress/mcp-driver")).resolve())

def unique_object(pairs):
    result = {}
    for key, value in pairs:
        assert key not in result, f"Duplicate JSON reply key: {key}"
        result[key] = value
    return result



def request(method, params=None, ident=1):
    message = {"jsonrpc": "2.0", "id": ident, "method": method}
    if params is not None:
        message["params"] = params
    return message


def initialize(version="2025-11-25"):
    return request("initialize", {"protocolVersion": version,
        "capabilities": {}, "clientInfo": {"name": "regression", "version": "1"}})


INITIALIZED = {"jsonrpc": "2.0", "method": "notifications/initialized"}


def wire(message):
    if isinstance(message, bytes):
        return message
    return (json.dumps(message, ensure_ascii=False) + "\n").encode()


def run(messages, empty=False):
    process = subprocess.run([DRIVER] + (["empty"] if empty else []),
        input=b"".join(wire(m) for m in messages), capture_output=True, timeout=10)
    assert process.returncode == 0, process.stderr.decode(errors="replace")
    assert not process.stderr, process.stderr
    return [json.loads(line, object_pairs_hook=unique_object) for line in process.stdout.splitlines()]


def call(name, arguments=None):
    return request("tools/call", {"name": name, "arguments": arguments or {}})


def initialized(*messages, empty=False):
    replies = run([initialize(), INITIALIZED, *messages], empty=empty)
    assert replies[0]["result"]["protocolVersion"] == "2025-11-25"
    return replies[1:]


# Handshake, negotiation, lifecycle and notification silence.
assert run([request("ping")])[0]["result"] == {}
assert run([request("tools/list")])[0]["error"]["code"] == -32600
assert run([initialize(), request("tools/list")])[1]["error"]["code"] == -32600
for version in ("2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25", "future"):
    reply = run([initialize(version)])[0]
    assert reply["result"]["protocolVersion"] == ("2025-11-25" if version == "future" else version)
assert initialized(initialize())[0]["error"]["code"] == -32602
assert initialized({"jsonrpc": "2.0", "method": "unknown/notification"}) == []
assert initialized(request("unknown"))[0]["error"]["code"] == -32601
assert run([request("initialize", {})])[0]["error"]["code"] == -32602
assert initialized(request("tools/list", {"cursor": "bad"}))[0]["error"]["code"] == -32602

# Schemas match the available, read-only surface.
tools = initialized(request("tools/list"))[0]["result"]["tools"]
assert {tool["name"] for tool in tools} >= {
    "list_sessions", "list_windows", "list_panes", "capture_pane", "get_program_status"}
for tool in tools:
    assert isinstance(tool["annotations"]["readOnlyHint"], bool)
    assert tool["inputSchema"]["additionalProperties"] is False

# Real tmux session/window/pane structures; quotes and Unicode survive JSON.
replies = initialized(call("list_sessions"), call("list_windows", {"session_id": "$0"}),
    call("list_panes", {"window_id": "@0"}), call("capture_pane", {"pane_id": "%0"}),
    call("get_program_status", {"pane_id": "%0"}))
for reply in replies:
    result = reply["result"]
    assert result["isError"] is False
    assert json.loads(result["content"][0]["text"]) == result["structuredContent"]
assert replies[0]["result"]["structuredContent"]["sessions"][0]["name"] == 'test "quoted" λ'
assert replies[1]["result"]["structuredContent"]["windows"][0]["name"] == "editor"
assert replies[2]["result"]["structuredContent"]["panes"][0]["id"] == "%0"
assert replies[3]["result"]["structuredContent"]["text"].startswith('hello "MCP" λ\n')
statuses = replies[4]["result"]["structuredContent"]["statuses"]
assert [(s["id"], s["state"], s["time"]) for s in statuses] == [
    ("", "working", 1234567891), ("sub1", "blocked", 1234567890)]
assert statuses[1]["kind"] == "question"
assert initialized(call("list_sessions"), empty=True)[0]["result"]["structuredContent"]["sessions"] == []
assert initialized(call("capture_pane", {"pane_id": "%999"}))[0]["result"]["isError"] is True

# Invalid arguments and targets never become tmux format or shell commands.
for name, arguments in [
    ("not_a_tool", {}), ("list_sessions", {"extra": True}),
    ("list_windows", {"session_id": "test"}),
    ("list_panes", {"window_id": "@0; run-shell nope"}),
    ("capture_pane", {"pane_id": "%0", "history_lines": -1}),
    ("capture_pane", {"pane_id": "%0", "history_lines": 1001}),
    ("capture_pane", {"pane_id": "%0", "history_lines": 0.5}),
    ("capture_pane", {"pane_id": "%0", "history_lines": "1"}),
]:
    assert initialized(call(name, arguments))[0]["error"]["code"] == -32602, (name, arguments)
assert initialized(call("capture_pane", {"pane_id": "%0", "history_lines": 1000}))[0]["result"]["isError"] is False

# Request IDs must round-trip without double rounding, including escaped keys.
for ident in ("", "a\"\\λ", "\x7f\u0085", 0, -1, 9007199254740993, 9223372036854775807):
    assert initialized(request("ping", ident=ident))[0]["id"] == ident
assert initialized(b'{"jsonrpc":"2.0","i\\u0064":9007199254740993,"method":"ping"}\n')[0]["id"] == 9007199254740993
for invalid in [
    b'{', b'{"a":01}', b'{"a":1.}', b'{"a":1e}', b'{"a":1e9999}',
    b'{"a":"\x01"}', b'{"a":"\\u0000"}', b'{"a":1,"a":2}', b'{}{}',
    b'{"jsonrpc":"2.0","id":1,"method":"ping","meth\\u006fd":"initialize"}',
    b'{"jsonrpc":"2.0","id":1,"method":"ping"}\x00',
    b'\x0b{}', b'{"a":"\xff"}', b'{"a":"\\uD800"}',
    b'{"a":' * 65 + b'0' + b'}' * 65,
]:
    assert run([invalid + b"\n"])[0]["error"]["code"] == -32700, invalid
for invalid in ([], {}, {"jsonrpc": "2.0", "id": None, "method": "ping"}):
    assert run([invalid])[0]["error"]["code"] == -32600
assert run([request("ping", [])])[0]["error"]["code"] == -32602

# Malformed frames do not poison subsequent valid requests; CRLF is accepted.
assert run([b'{\n', wire(request("ping")).replace(b'\n', b'\r\n')])[1]["result"] == {}
assert run([b'{"jsonrpc":"2.0"}'])[0]["error"]["code"] == -32700  # incomplete EOF frame
assert run([b'x' * (1024 * 1024 + 1)])[0]["error"]["code"] == -32700

# More than one event-loop dispatch worth of frames, EOF and output draining.
replies = initialized(*(request("ping", ident=n) for n in range(200)))
assert [r["id"] for r in replies] == list(range(200))

# A client that waits to read output must not deadlock its write side.
process = subprocess.Popen([DRIVER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
    stderr=subprocess.PIPE)
input_pipe = process.stdin
process.stdin = None

def writer():
    input_pipe.write(wire(initialize()) + wire(INITIALIZED) +
        b''.join(wire(request("ping", ident="x" * 60000 + str(n))) for n in range(20)))
    input_pipe.close()

thread = threading.Thread(target=writer, daemon=True)
thread.start()
time.sleep(0.05)
output, errors = process.communicate(timeout=10)
assert process.returncode == 0
thread.join(timeout=1)
assert not thread.is_alive()
assert not errors
assert len(output.splitlines()) == 21

# Fragmented input must wait for a complete frame without responding early.
process = subprocess.Popen([DRIVER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
    stderr=subprocess.PIPE)
message = wire(request("ping"))
process.stdin.write(message[:10])
process.stdin.flush()
assert not select.select([process.stdout], [], [], 0.05)[0]
process.stdin.write(message[10:])
process.stdin.close()
assert select.select([process.stdout], [], [], 10)[0], "fragmented reply timed out"
assert json.loads(process.stdout.readline())["result"] == {}
assert process.wait(timeout=10) == 0
assert not process.stderr.read()
print("PASS: MCP lifecycle, tools, tmux state, framing, limits and backpressure")
