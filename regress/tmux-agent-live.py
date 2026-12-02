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
import fcntl,json,os,sys,time
from pathlib import Path
root=Path(__file__).resolve().parent
# Keep the real process PID and give Linux's foreground-command lookup the
# same argv[0] as the Codex executable, rather than the Python interpreter.
if os.environ.get('TMUX_AGENT_FIXTURE_ARGV0') != str(root):
    env=dict(os.environ,TMUX_AGENT_FIXTURE_ARGV0=str(root),PYTHONHOME=sys.base_prefix)
    os.execve(sys.executable,['codex',str(Path(__file__).resolve())],env)
with (root/'writer.lock').open('w') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX)
    os.set_inheritable(lock.fileno(),True)
    (root/'ready.json').write_text(json.dumps({'pid':os.getpid()}))
    last=None
    while not (root/'release').exists():
        if (root/'title').exists():
            title=(root/'title').read_text()
            if title!=last:
                sys.stdout.write('\\033]0;'+title+'\\007')
                sys.stdout.flush()
                last=title
        time.sleep(0.03)
''')
            agent.chmod(0o755)
            command = module.new_topic_command(Path(binary), root / "scripts/tmux-agent",
                str(agent), ["resume"], project)
            name = command[command.index("-s") + 1]
            start = command.index("new-session")
            # Keep the test detached, on its private server; launch production
            # pane arguments unchanged, including direct exec into the agent.
            subprocess.run([*tmux, "new-session", "-d", *command[start + 1:]], check=True, timeout=15)
            try:
                wait_until(lambda: (project / "ready.json").exists())
            except AssertionError:
                print(run("capture-pane", "-p", "-t", name).stdout, flush=True)
                raise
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

            # Task windows created without tmux-agent inherit the topic's
            # title following too, rather than only the original agent pane.
            managed = project / "managed-task"
            managed.mkdir()
            managed_agent = managed / "codex"
            managed_agent.write_text(agent.read_text())
            selected = run("display-message", "-p", "-t", name, "#{window_id}", check=True).stdout.strip()
            managed_window, managed_pane = run("new-window", "-d", "-P", "-F", "#{window_id} #{pane_id}",
                "-n", "legacy-branch", "-t", name, "--", sys.executable, str(managed_agent), check=True).stdout.split()
            wait_until(lambda: (managed / "ready.json").exists())
            (managed / "title").write_text("⠧ New managed task | " + project.name)
            wait_until(lambda: run("display-message", "-p", "-t", managed_window, "#{window_name}", check=True).stdout.strip() == "New managed task")
            assert run("display-message", "-p", "-t", name, "#{window_id}", check=True).stdout.strip() == selected
            (managed / "release").touch()
            wait_until(lambda: managed_window not in run("list-windows", "-a", "-F", "#{window_id}", check=True).stdout.splitlines())

            # Match the reported bug using actual OSC 0 bytes from the
            # launched process, including when another pane/window has focus.
            pane = run("display-message", "-p", "-t", window, "#{pane_id}", check=True).stdout.strip()
            sibling = run("split-window", "-d", "-P", "-F", "#{pane_id}", "-t", pane, "sleep 60", check=True).stdout.strip()
            run("select-pane", "-t", sibling, check=True)
            run("set-hook", "-g", "pane-title-changed", "set-option -g @existing-title-hook yes", check=True)
            run("set-option", "-g", "@existing-title-hook", "no", check=True)
            run("rename-window", "-t", window, "yves/regop_docs", check=True)
            def emit_title(value):
                (project / "title.tmp").write_text(value)
                (project / "title.tmp").replace(project / "title")
                wait_until(lambda: run("display-message", "-p", "-t", pane, "#{pane_title}", check=True).stdout.strip() == value)
            def window_name():
                return run("display-message", "-p", "-t", window, "#{window_name}", check=True).stdout.strip()
            emit_title("⠧ Dumper | " + project.name)
            wait_until(lambda: window_name() == "Dumper")
            assert run("display-message", "-p", "-t", window, "#{E:set-titles-string}", check=True).stdout.strip() == "⚪ Dumper"
            assert run("show-options", "-gv", "@existing-title-hook", check=True).stdout.strip() == "yes"
            assert run("display-message", "-p", "-t", "keeper", "#{window_name}", check=True).stdout.strip() != "Dumper"
            # Spinner-only changes do not undo a manual window name.
            run("rename-window", "-t", window, "pinned", check=True)
            emit_title("⠼ Dumper | " + project.name)
            time.sleep(1.2)
            assert window_name() == "pinned"
            # Quotes, formats and tmux command separators stay literal.
            literal_title = "Dumper #{pid}; set-option -g @title-injected yes 'quoted' | details"
            emit_title("⠋ " + literal_title + " | " + project.name)
            wait_until(lambda: window_name() == literal_title)
            assert run("show-options", "-gqv", "@title-injected").stdout.strip() == ""
            emit_title("")
            wait_until(lambda: window_name() == expected)
            run("select-pane", "-t", sibling, "-T", "Other pane", check=True)
            time.sleep(1.2)
            assert window_name() == expected
            run("kill-pane", "-t", sibling, check=True)

            (project / "release").touch()
            wait_until(lambda: window not in run("list-windows", "-a", "-F", "#{window_id}", check=True).stdout.splitlines())
            with (project / "writer.lock").open('r') as lock:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            assert run("has-session", "-t", name).returncode == (0 if keep_other_window else 1)
            assert run("has-session", "-t", "keeper").returncode == 0
    finally:
        run("kill-server")
print("PASS: direct agent process, pane exit, writer lock release, task-title propagation and surviving topic windows")
