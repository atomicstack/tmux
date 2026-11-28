#!/usr/bin/env python3
"""Check agent exit and lock release on an isolated real tmux server."""
import fcntl
import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[1]
loader = importlib.machinery.SourceFileLoader("tmux_agent", str(root / "scripts/tmux-agent"))
spec = importlib.util.spec_from_loader(loader.name, loader)
module = importlib.util.module_from_spec(spec)
loader.exec_module(module)
binary = str(Path(sys.argv[1] if len(sys.argv) > 1 else root / "tmux").resolve())


def wait_until(condition):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.03)
    raise AssertionError("Timed out waiting for agent lifecycle")


with tempfile.TemporaryDirectory(prefix="tmux-agent-live-") as tmp:
    directory = Path(tmp)
    socket = directory / "socket"
    tmux = [binary, "-S", str(socket), "-f", "/dev/null"]
    def run(*args, **kwargs):
        return subprocess.run([*tmux, *args], capture_output=True, text=True, timeout=15, **kwargs)
    try:
        run("new-session", "-d", "-s", "keeper", "sleep 60", check=True)
        original_title = "⚪ #{session_name}:#{window_index} #{window_name}"
        run("set-option", "-g", "set-titles-string", original_title, check=True)
        for keep_other_window in (False, True):
            project = directory / ("with #{pid}" if keep_other_window else "single pane")
            project.mkdir()
            agent = project / "codex"
            agent.write_text('''#!/usr/bin/env python3
import fcntl,json,os,time
from pathlib import Path
root=Path(__file__).resolve().parent
with (root/'writer.lock').open('w') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX)
    os.set_inheritable(lock.fileno(),True)
    (root/'ready.json').write_text(json.dumps({'pid':os.getpid()}))
    while not (root/'release').exists():time.sleep(0.03)
''')
            agent.chmod(0o755)
            command = module.new_topic_command(Path(binary), root / "scripts/tmux-agent",
                str(agent), ["resume"], project)
            name = command[command.index("-s") + 1]
            start = command.index("new-session")
            # Keep the test detached, on its private server; launch production
            # pane arguments unchanged, including direct exec into the agent.
            subprocess.run([*tmux, "new-session", "-d", *command[start + 1:]], check=True, timeout=15)
            wait_until(lambda: (project / "ready.json").exists())
            pid = json.loads((project / "ready.json").read_text())["pid"]
            pane_pid = int(run("display-message", "-p", "-t", name, "#{pane_pid}", check=True).stdout)
            assert pid == pane_pid, (pid, pane_pid, "agent still has a supervisor or shell")
            expected = "codex-" + project.name
            actual = run("display-message", "-p", "-t", name, "#{window_name}", check=True).stdout.strip()
            assert actual == expected, (actual, expected)
            actual = run("display-message", "-p", "-t", name, "#{pane_title}", check=True).stdout.strip()
            assert actual == expected, (actual, expected)
            assert run("show-options", "-v", "-t", name, "set-titles-string", check=True).stdout.strip() == "⚪ #{window_name}"
            assert run("show-options", "-gv", "set-titles-string", check=True).stdout.strip() == original_title

            window = run("display-message", "-p", "-t", name, "#{window_id}", check=True).stdout.strip()
            if keep_other_window:
                other = run("new-window", "-d", "-P", "-F", "#{window_id}", "-n", "tests", "-t", name, "sleep 60", check=True).stdout.strip()
                run("select-window", "-t", other, check=True)
                assert run("display-message", "-p", "-t", name, "#{E:set-titles-string}", check=True).stdout.strip() == "⚪ tests"

            (project / "release").touch()
            wait_until(lambda: window not in run("list-windows", "-a", "-F", "#{window_id}", check=True).stdout.splitlines())
            with (project / "writer.lock").open('r') as lock:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            assert run("has-session", "-t", name).returncode == (0 if keep_other_window else 1)
            assert run("has-session", "-t", "keeper").returncode == 0
    finally:
        run("kill-server")
print("PASS: direct agent process, pane exit, writer lock release, literal titles and surviving topic windows")
