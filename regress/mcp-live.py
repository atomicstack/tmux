#!/usr/bin/env python3
"""Full MCP client/server and PTY tests, using only a private tmux server."""
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import time

binary = str(Path(sys.argv[1] if len(sys.argv) > 1 else "./tmux").resolve())


class Client:
    def __init__(self, command, session, environment=None):
        arguments = [*command, "-M"]
        if session is not None:
            arguments += ["-t", session]
        self.process = subprocess.Popen(arguments, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment, bufsize=0)
        self.buffer = bytearray()
        self.sequence = 0
        self.replies = {}
        self.notifications = []
        self.request("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
            "clientInfo": {"name": "live-regression", "version": "2"}})
        self.send("notifications/initialized", notify=True)

    def send(self, method, params=None, notify=False):
        self.sequence += 1
        request = {"jsonrpc": "2.0", "method": method}
        if not notify:
            request["id"] = self.sequence
        if params is not None:
            request["params"] = params
        self.process.stdin.write((json.dumps(request) + "\n").encode())
        return self.sequence

    def read(self):
        while b"\n" not in self.buffer:
            assert select.select([self.process.stdout], [], [], 10)[0], "MCP reply timed out"
            data = os.read(self.process.stdout.fileno(), 65536)
            assert data, "MCP connection closed unexpectedly"
            self.buffer.extend(data)
        line, _, rest = self.buffer.partition(b"\n")
        self.buffer = bytearray(rest)
        message = json.loads(line)
        if "id" in message:
            self.replies[message["id"]] = message
        else:
            self.notifications.append(message)

    def receive(self, ident):
        while ident not in self.replies:
            self.read()
        reply = self.replies.pop(ident)
        assert "error" not in reply, reply
        return reply["result"]

    def request(self, method, params=None):
        return self.receive(self.send(method, params))

    def call(self, tool, **arguments):
        return self.request("tools/call", {"name": tool, "arguments": arguments})

    def data(self, tool, **arguments):
        result = self.call(tool, **arguments)
        assert not result["isError"], result
        return result["structuredContent"]

    def close(self):
        self.process.stdin.close()
        self.process.stdin = None
        output, errors = self.process.communicate(timeout=10)
        assert self.process.returncode == 0, errors
        assert not errors, errors
        for line in (self.buffer + output).splitlines():
            json.loads(line)  # No human-readable shutdown output in the MCP stream.


with tempfile.TemporaryDirectory(prefix="tmux-mcp-") as directory:
    socket = directory + "/socket"
    command = [binary, "-S", socket, "-f", "/dev/null"]
    connections = []
    try:
        subprocess.run(command + ["new-session", "-d", "-s", "topic-one",
            "printf '\\033]7501;state=working:app=codex\\007mcp fixture\\n'; exec sleep 60"],
            check=True, timeout=10)
        subprocess.run(command + ["new-session", "-d", "-s", "topic-two", "exec sleep 60"],
            check=True, timeout=10)
        one = Client(command, "topic-one")
        connections.append(one)
        two = Client(command, "topic-two")
        connections.append(two)
        assert len(one.request("tools/list")["tools"]) == 16
        home = one.data("get_context")
        other = two.data("get_context")
        home_id, other_id = home["home_session_id"], other["home_session_id"]
        assert home_id != other_id
        original = one.data("list_windows")["windows"][0]
        pane = one.data("list_panes", window_id=original["id"])["panes"][0]
        for attempt in range(100):
            statuses = one.data("get_program_status", pane_id=pane["id"])["statuses"]
            if statuses:
                break
            time.sleep(0.02)
        assert statuses[0]["state"] == "working", statuses
        assert "mcp fixture" in one.data("capture_pane", pane_id=pane["id"])["text"]

        # Correctly infer the launching pane's session on this exact server.
        server_pid = subprocess.check_output(command + ["display-message", "-p", "#{pid}"], text=True).strip()
        environment = dict(os.environ, TMUX=f"{socket},{server_pid},{home_id[1:]}", TMUX_PANE=pane["id"])
        inferred = Client(command, None, environment)
        connections.append(inferred)
        assert inferred.data("get_context")["home_session_id"] == home_id

        assert one.call("create_window", session_id=other_id, cwd=directory, command="")["isError"]
        work = one.data("create_window", cwd=directory, name="work", command="/bin/sh")
        assert work["target"]["session_id"] == home_id
        assert len(two.data("list_windows")["windows"]) == 1
        work_pane = work["target"]["pane_id"]
        cursor = one.data("read_output", pane_id=work_pane)["cursor"]
        one.data("send_input", pane_id=work_pane, text="printf 'MCP_PROBE:%s\\n' ok", keys=["Enter"])
        matched = one.data("wait_for_output", pane_id=work_pane, cursor=cursor,
            text="MCP_PROBE:ok", timeout_ms=5000)
        assert matched["matched"]
        split = one.data("create_pane", pane_id=work_pane, cwd=directory, command="/bin/sh")
        assert split["target"]["session_id"] == home_id
        one.data("select_pane", pane_id=split["target"]["pane_id"])
        assert one.data("get_context")["selected_pane_id"] == split["target"]["pane_id"]
        one.data("select_window", window_id=original["id"])

        resources = one.request("resources/list")["resources"]
        uri = next(r["uri"] for r in resources if f'/panes/{pane["id"][1:]}/status' in r["uri"])
        one.request("resources/subscribe", {"uri": uri})
        status_wait = one.send("tools/call", {"name": "wait_for_status_change", "arguments": {
            "pane_id": pane["id"], "timeout_ms": 5000}})
        assert one.request("ping") == {}
        subprocess.run(command + ["respawn-pane", "-k", "-t", pane["id"],
            "printf '\\033]7501;state=done:app=codex\\007'; exec sleep 60"], check=True)
        assert one.receive(status_wait)["structuredContent"]["changed"]
        # Respawn first clears the old record; wait until the new report arrives.
        for attempt in range(100):
            statuses = one.data("get_program_status", pane_id=pane["id"])["statuses"]
            if statuses and statuses[0]["state"] == "done":
                break
            time.sleep(0.02)
        assert statuses and statuses[0]["state"] == "done"
        while not any(n.get("params", {}).get("uri") == uri for n in one.notifications):
            one.read()
        one.request("resources/unsubscribe", {"uri": uri})

        moved = one.data("move_window", window_id=work["target"]["window_id"],
            destination_session_id=other_id, allow_cross_session=True)
        assert moved["target"]["session_id"] == other_id
        assert one.call("select_window", window_id=work["target"]["window_id"])["isError"]
        one.data("select_window", window_id=work["target"]["window_id"],
            session_id=other_id, allow_cross_session=True)
        assert one.data("get_context")["home_session_id"] == home_id
        assert len(two.data("list_windows")["windows"]) == 2
        # A manually launched MCP client must respond to Ctrl+C/SIGINT.
        interrupted = Client(command, "topic-one")
        interrupted.process.send_signal(signal.SIGINT)
        assert interrupted.process.wait(timeout=5) == 128 + signal.SIGINT
        interrupted.process.stdin.close()
        subprocess.run(command + ["has-session", "-t", "topic-one"], check=True)
        for connection in connections:
            connection.close()
        connections.clear()
        subprocess.run(command + ["has-session", "-t", "topic-one"], check=True)
        subprocess.run(command + ["has-session", "-t", "topic-two"], check=True)
        print("PASS: native MCP startup, two topic sessions, PTY input, creation, moves, waits, subscriptions, SIGINT and EOF")
    finally:
        for connection in connections:
            if connection.process.poll() is None:
                connection.process.kill()
                connection.process.wait()
        subprocess.run(command + ["kill-server"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
