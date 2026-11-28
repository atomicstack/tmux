#!/usr/bin/env python3
"""Test topic defaults, intentional cross-session work, cursors and events."""
import base64
import json
import os
from pathlib import Path
import select
import subprocess
import time

DRIVER = str(Path(os.environ.get("MCP_TEST_DRIVER", "regress/mcp-driver")).resolve())

def unique_object(pairs):
    result = {}
    for key, value in pairs:
        assert key not in result, f"Duplicate JSON reply key: {key}"
        result[key] = value
    return result


def validate_schema(value, schema, root=None, path="result"):
    """Validate the JSON Schema subset emitted by the native discovery code."""
    root = schema if root is None else root
    if "$ref" in schema:
        assert schema["$ref"].startswith("#/$defs/")
        return validate_schema(value, root["$defs"][schema["$ref"].split("/")[-1]], root, path)
    types = {"object": dict, "array": list, "string": str,
             "boolean": bool, "integer": int}
    assert type(value) is types[schema["type"]], (path, value, schema)
    if "enum" in schema:
        assert value in schema["enum"], (path, value)
    if isinstance(value, dict):
        assert set(schema.get("required", [])) <= value.keys(), (path, value, schema)
        properties = schema.get("properties", {})
        if schema.get("additionalProperties") is False:
            assert value.keys() <= properties.keys(), (path, value, schema)
        for key in value.keys() & properties.keys():
            validate_schema(value[key], properties[key], root, path + "." + key)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            validate_schema(item, schema["items"], root, f"{path}[{index}]")



class Client:
    def __init__(self, mode="default"):
        self.process = subprocess.Popen([DRIVER, mode], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.buffer = bytearray()
        self.sequence = 0
        self.notifications = []
        self.replies = {}
        self.calls = {}
        self.schemas = {}
        self.initialization = self.request("initialize", {"protocolVersion": "2025-11-25",
            "capabilities": {}, "clientInfo": {"name": "topics-test", "version": "1"}})
        self.send("notifications/initialized", notify=True)
        catalog = self.request("tools/list")["tools"]
        self.schemas = {tool["name"]: tool["outputSchema"] for tool in catalog}
        for tool in catalog:
            for prop in tool["inputSchema"]["properties"].values():
                assert prop["description"]

    def send(self, method, params=None, notify=False, ident=None):
        self.sequence += 1
        if ident is None:
            ident = self.sequence
        if method == "tools/call":
            self.calls[ident] = params["name"]
        message = {"jsonrpc": "2.0", "method": method}
        if not notify:
            message["id"] = ident
        if params is not None:
            message["params"] = params
        data = (json.dumps(message, ensure_ascii=False) + "\n").encode()
        self.process.stdin.write(data)
        return ident

    def read(self, timeout=5):
        end = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            remaining = end - time.monotonic()
            assert remaining > 0 and select.select([self.process.stdout], [], [], remaining)[0], "MCP message timed out"
            chunk = os.read(self.process.stdout.fileno(), 65536)
            assert chunk, f"MCP driver exited: {self.process.poll()}"
            self.buffer.extend(chunk)
        line, _, rest = self.buffer.partition(b"\n")
        self.buffer = bytearray(rest)
        message = json.loads(line, object_pairs_hook=unique_object)
        if "method" in message:
            self.notifications.append(message)
        else:
            result = message.get("result", {})
            if "structuredContent" in result and not result.get("isError"):
                validate_schema(result["structuredContent"], self.schemas[self.calls[message["id"]]])
            self.replies[message["id"]] = message
        return message

    def receive(self, ident):
        while ident not in self.replies:
            self.read()
        return self.replies.pop(ident)

    def request(self, method, params=None):
        response = self.receive(self.send(method, params))
        assert "error" not in response, response
        return response["result"]

    def call(self, tool_name, **arguments):
        return self.request("tools/call", {"name": tool_name, "arguments": arguments})

    def data(self, tool_name, **arguments):
        result = self.call(tool_name, **arguments)
        assert not result["isError"], result
        return result["structuredContent"]

    def notification(self, uri=None, method="notifications/resources/updated"):
        deadline = time.monotonic() + 5
        while True:
            for index, message in enumerate(self.notifications):
                if message["method"] == method and (uri is None or message.get("params", {}).get("uri") == uri):
                    return self.notifications.pop(index)
            self.read(deadline - time.monotonic())

    def close(self):
        if self.process.poll() is None:
            self.process.stdin.close()
            self.process.stdin = None
            output, errors = self.process.communicate(timeout=10)
            assert self.process.returncode == 0, errors.decode(errors="replace")
            assert not errors, errors
            for line in (self.buffer + output).splitlines():
                message = json.loads(line, object_pairs_hook=unique_object)
                if "id" in message:
                    self.replies[message["id"]] = message
        else:
            errors = self.process.stderr.read()
            assert self.process.returncode == 0, errors

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        if kind is not None and self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        else:
            self.close()


with Client("multi") as c:
    assert "One terminal tab/topic is one tmux SESSION" in c.initialization["instructions"]
    context = c.data("get_context")
    assert context["home_session_id"] == "$0" and context["origin_pane"] == "%0"
    assert context["scope_source"] == "launching terminal session"
    assert len(c.data("list_sessions")["sessions"]) == 2
    assert c.data("list_windows")["windows"][0]["id"] == "@0"
    assert c.call("capture_pane", pane_id="%1")["isError"]
    assert c.call("create_window", session_id="$1", cwd="/tmp", command="")["isError"]
    window = c.data("create_window", cwd="/tmp", name="topic job", command="")
    assert window["target"]["session_id"] == "$0"
    assert len(c.data("list_windows")["windows"]) == 2
    other = c.data("list_windows", session_id="$1", allow_cross_session=True)
    assert len(other["windows"]) == 1
    pane = c.data("create_pane", pane_id="%0", cwd="/tmp", command="")
    assert pane["target"]["session_id"] == "$0"
    assert len(c.data("list_panes", window_id="@0")["panes"]) == 2
    c.data("select_window", window_id=window["target"]["window_id"])
    c.data("select_pane", pane_id="%0")
    assert c.data("get_context")["selected_window_id"] == "@0"
    assert c.call("move_window", window_id=window["target"]["window_id"], destination_session_id="$1")["isError"]
    moved = c.data("move_window", window_id=window["target"]["window_id"], destination_session_id="$1", allow_cross_session=True)
    assert moved["target"]["session_id"] == "$1"
    assert moved["context"]["home_session_id"] == "$0"
    # Intentional operations elsewhere do not silently change the home topic.
    remote = c.data("create_window", session_id="$1", allow_cross_session=True,
        cwd="/tmp", name="intentional other job", command="")
    assert remote["target"]["session_id"] == "$1"
    assert c.data("get_context")["home_session_id"] == "$0"
    assert c.call("bind_session", session_id="$1")["isError"]
    assert c.call("create_window", cwd="/no/such/tmux/directory", command="")["isError"]
    # No implicit wrong-topic target is accepted even after an intentional move.
    assert c.call("select_window", window_id=remote["target"]["window_id"])["isError"]
    c.data("select_window", window_id=remote["target"]["window_id"], session_id="$1", allow_cross_session=True)

with Client("unbound") as c:
    assert not c.data("get_context")["bound"]
    assert c.call("create_window", cwd="/tmp", command="")["isError"]
    c.data("bind_session", session_id="$0")
    assert c.data("create_window", cwd="/tmp", command="")["target"]["session_id"] == "$0"

with Client("explicit") as c:
    assert c.data("get_context")["home_session_id"] == "$1"
with Client("missing") as c:
    assert not c.data("get_context")["session_exists"]
    assert c.call("create_window", cwd="/tmp", command="")["isError"]
with Client("readonly") as c:
    assert not c.data("get_context")["writable"]
    assert c.call("create_window", cwd="/tmp", command="")["isError"]
    assert c.call("select_pane", pane_id="%0")["isError"]

with Client("stream") as c:
    initial = c.data("read_output", pane_id="%0")
    cursor = initial["cursor"]
    assert initial["bytes"] == 0 and not initial["gap"]
    resources = c.request("resources/list")["resources"]
    uri = next(r["uri"] for r in resources if "/panes/0/status" in r["uri"])
    c.request("resources/subscribe", {"uri": uri})
    baseline = c.data("get_program_status", pane_id="%0")["revision"]
    output_wait = c.send("tools/call", {"name": "wait_for_output", "arguments": {
        "pane_id": "%0", "cursor": cursor, "text": "ready", "timeout_ms": 3000}})
    status_wait = c.send("tools/call", {"name": "wait_for_status_change", "arguments": {
        "pane_id": "%0", "after": baseline, "timeout_ms": 3000}})
    # Waiting calls must not block a later request.
    assert c.request("ping") == {}
    assert c.receive(output_wait)["result"]["structuredContent"]["matched"]
    changed = c.receive(status_wait)["result"]["structuredContent"]
    assert changed["changed"] and not changed["timed_out"]
    c.notification(uri)
    status = json.loads(c.request("resources/read", {"uri": uri})["contents"][0]["text"])
    assert status["statuses"][0]["state"] == "done"
    assert len(status["statuses"]) == 1  # sub1's clear record was removed.
    output = c.data("read_output", pane_id="%0", cursor=cursor)
    raw = base64.b64decode(output["data_base64"])
    assert raw.startswith(b"ready\r\n") and b"\x1b]7501" in raw
    assert c.data("read_output", pane_id="%0", cursor=output["cursor"])["bytes"] == 0
    assert c.call("read_output", pane_id="%0", cursor="another-server:%0:0")["isError"]
    c.request("resources/unsubscribe", {"uri": uri})

with Client() as c:
    # Existing screen text is useful without establishing an output cursor.
    assert c.data("wait_for_output", pane_id="%0", text="hello", timeout_ms=0)["matched"]
    assert c.data("wait_for_output", pane_id="%0", text="absent", timeout_ms=0)["timed_out"]
    pending = c.send("tools/call", {"name": "wait_for_output", "arguments": {
        "pane_id": "%0", "text": "absent", "timeout_ms": 100}})
    assert c.receive(pending)["result"]["structuredContent"]["timed_out"]
    pending = c.send("tools/call", {"name": "wait_for_output", "arguments": {
        "pane_id": "%0", "text": "absent", "timeout_ms": 100}}, ident=9007199254740993)
    c.send("notifications/cancelled", {"requestId": pending}, notify=True)
    other = c.send("tools/call", {"name": "wait_for_output", "arguments": {
        "pane_id": "%0", "text": "absent", "timeout_ms": 200}})
    c.receive(other)
    assert pending not in c.replies

with Client("overflow") as c:
    cursor = c.data("read_output", pane_id="%0")["cursor"]
    pending = c.send("tools/call", {"name": "wait_for_output", "arguments": {
        "pane_id": "%0", "cursor": cursor, "text": "never", "timeout_ms": 2000}})
    assert c.receive(pending)["result"]["isError"]
    output = c.data("read_output", pane_id="%0", cursor=cursor, max_bytes=3)
    assert output["gap"] and int(output["lost_bytes"]) == 300000 - 256 * 1024
    assert base64.b64decode(output["data_base64"]) == b"xxx" and output["more"]

with Client("stale") as c:
    original = c.data("get_program_status", pane_id="%0")
    assert original["statuses"][0]["stale"] is False
    changed = c.data("wait_for_status_change", pane_id="%0", after=original["revision"], timeout_ms=3000)
    assert changed["changed"] and changed["statuses"][0]["stale"]

with Client("removed") as c:
    result = c.data("wait_for_status_change", pane_id="%0", timeout_ms=2000)
    assert result["changed"] and not result["exists"]

with Client("deleted") as c:
    result = c.data("wait_for_status_change", pane_id="%0", timeout_ms=2000)
    assert not result["exists"]
    context = c.data("get_context")
    assert context["home_session_id"] == "$0" and not context["session_exists"]
    assert c.call("create_window", cwd="/tmp", command="")["isError"]
    assert c.data("create_window", session_id="$1", allow_cross_session=True,
        cwd="/tmp", command="")["target"]["session_id"] == "$1"

with Client("other-server") as c:
    assert not c.data("get_context")["bound"]
    assert c.call("create_window", cwd="/tmp", command="")["isError"]

with Client("input") as c:
    cursor = c.data("read_output", pane_id="%0")["cursor"]
    invalid = c.send("tools/call", {"name": "send_input", "arguments": {
        "pane_id": "%0", "text": "DO NOT SEND", "keys": ["NotAValidKey"]}})
    assert c.receive(invalid)["error"]["code"] == -32602
    assert c.data("send_input", pane_id="%0", text="literal text", keys=["Enter"])["sent"]
    c.data("wait_for_output", pane_id="%0", cursor=cursor, text="literal text", timeout_ms=2000)
    output = c.data("read_output", pane_id="%0", cursor=cursor)
    assert base64.b64decode(output["data_base64"]) == b"literal text\r"

with Client("binary") as c:
    cursor = c.data("read_output", pane_id="%0")["cursor"]
    c.data("wait_for_output", pane_id="%0", cursor=cursor, text="A", timeout_ms=2000)
    output = c.data("read_output", pane_id="%0", cursor=cursor)
    assert base64.b64decode(output["data_base64"]) == b"A\x00\xff\x1b\n"

with Client() as c:
    # Duplicate request IDs cannot replace or leak the original pending wait.
    arguments = {"pane_id": "%0", "text": "never", "timeout_ms": 100}
    c.send("tools/call", {"name": "wait_for_output", "arguments": arguments}, ident="same")
    c.send("ping", ident="same")
    assert c.receive("same")["error"]["code"] == -32600
    assert c.receive("same")["result"]["structuredContent"]["timed_out"]

print("PASS: topic scopes, intentional cross-session work, output cursors, waits and resources")

with Client("other-server") as c:
    # Help and prompts work before binding, without performing any actions.
    assert "prompts" in c.initialization["capabilities"]
    before = c.data("list_sessions")
    resources = c.request("resources/list")["resources"]
    help_resource = next(r for r in resources if r["uri"].endswith("/help"))
    manual = c.request("resources/read", {"uri": help_resource["uri"]})["contents"][0]
    assert manual["mimeType"] == "text/markdown"
    assert manual["text"] == (Path(__file__).resolve().parent.parent / "MCP.md").read_text()
    c.request("resources/subscribe", {"uri": help_resource["uri"]})
    prompts = c.request("prompts/list")["prompts"]
    assert {p["name"] for p in prompts} == {"inspect_topic", "run_in_topic", "move_between_topics"}
    for prompt in prompts:
        result = c.request("prompts/get", {"name": prompt["name"], "arguments": {}})
        assert result["messages"][0]["role"] == "user"
        assert result["messages"][0]["content"]["type"] == "text"
        assert "get_context" in result["messages"][0]["content"]["text"]
    for method, params in [("prompts/list", {"cursor": "bad"}),
                           ("prompts/get", {"name": "unknown"}),
                           ("prompts/get", {"name": "run_in_topic", "arguments": {"command": "bad"}}),
                           ("prompts/get", {"name": "run_in_topic", "arguments": []})]:
        assert c.receive(c.send(method, params))["error"]["code"] == -32602
    assert c.data("list_sessions") == before
    assert not c.data("get_context")["bound"]
print("PASS: result schemas, parameter documentation, embedded help and workflow discovery")
