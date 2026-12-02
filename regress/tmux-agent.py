#!/usr/bin/env python3
"""Exercise launch boundaries, client configuration and configuration lifetime."""
import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

root = Path(__file__).resolve().parents[1]
loader = importlib.machinery.SourceFileLoader("tmux_agent", str(root / "scripts/tmux-agent"))
spec = importlib.util.spec_from_loader(loader.name, loader)
m = importlib.util.module_from_spec(spec)
loader.exec_module(m)


class AgentTests(unittest.TestCase):
    def test_forwarding_without_a_shell(self):
        with tempfile.TemporaryDirectory(prefix="tmux-agent-test-") as tmp:
            directory = Path(tmp)
            output = directory / "arguments.json"
            executable = directory / "capture args.py"
            executable.write_text("import json,sys\nfrom pathlib import Path\n" + f"Path({str(output)!r}).write_text(json.dumps(sys.argv[1:]))\n")
            arguments = ["resume", 'a "quote"', "$(touch SHOULD_NOT_EXIST)", "a;b", "", "line\nbreak"]
            command = m.new_topic_command(root / "tmux", executable,
                str(output), arguments, directory / 'project.$: name', shell="/bin/true")
            self.assertEqual(command[:4], [str(root / "tmux"), "-L", "tmux-agent", "new-session"])
            self.assertEqual(command[command.index("-c") + 1], str(directory / 'project.$: name'))
            self.assertRegex(command[command.index("-s") + 1], r"^project____name-[a-f0-9]{8}$")
            subprocess.run(command[command.index("--") + 1:], cwd=directory, check=True)
            self.assertEqual(json.loads(output.read_text()), ["--inside", str(output), *arguments])
            self.assertFalse((directory / "SHOULD_NOT_EXIST").exists())

    def test_keep_shell_is_explicit(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            marker = directory / "shell-ran"
            shell = directory / "fallback shell"
            shell.write_text("#!/bin/sh\ntouch " + str(marker) + "\n")
            shell.chmod(0o755)
            launcher = directory / "agent.py"
            launcher.write_text("import sys\nsys.exit(23)\n")
            for keep_shell in (False, True):
                command = m.new_topic_command(root / "tmux", launcher, "codex", [], directory,
                    shell=str(shell), keep_shell=keep_shell)
                result = subprocess.run(command[command.index("--") + 1:], cwd=directory)
                self.assertEqual(result.returncode, 0 if keep_shell else 23)
                self.assertEqual(marker.exists(), keep_shell)

    def test_inline_agents_replace_launcher(self):
        for name in ("codex", "claude"):
            with self.subTest(client=name), \
                    patch.object(m, "context", return_value=("/tmp/socket", "$7")), \
                    patch.object(m, "verify_mcp"), \
                    patch.object(m, "configure_titles"), \
                    patch.object(m.os, "execvpe", side_effect=SystemExit(23)) as execute, \
                    patch.object(m, "run_agent") as supervise, \
                    patch.object(m.tempfile, "TemporaryDirectory") as temporary:
                with self.assertRaises(SystemExit):
                    m.inside(name, ["resume"], root / "tmux", {})
                self.assertEqual(execute.call_args.args[1][-1], "resume")
                supervise.assert_not_called()
                temporary.assert_not_called()

    def test_installed_binary_resolution(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "tmux"
            binary.write_text("#!/bin/sh\n")
            binary.chmod(0o755)
            self.assertEqual(m.find_tmux(Path(tmp) / "tmux-agent"), binary)

    def test_client_configurations(self):
        arguments = ["resume", "--last", "literal;argument", ""]
        for name in ("codex", "claude", "gemini"):
            with self.subTest(client=name):
                with m.configured_agent(name, arguments, root / "tmux", '/tmp/a $socket', "$7", {}, {}) as (command, env):
                    self.assertEqual(command[0], name)
                    self.assertEqual(command[-len(arguments):], arguments)
                    if name == "codex":
                        options = dict(command[i + 1].split("=", 1) for i in range(1, len(command) - len(arguments), 2))
                        self.assertEqual(json.loads(options["mcp_servers.topic_tmux.args"]),
                            ["-S", '/tmp/a $socket', "-N", "-M", "-t", "$7"])
                        self.assertTrue(json.loads(options["mcp_servers.topic_tmux.required"]))
                    elif name == "claude":
                        config = json.loads(command[2])
                        self.assertEqual(config["mcpServers"]["topic_tmux"], dict(m.server_config(root / "tmux", '/tmp/a $socket', "$7"), timeout=330000))
                        self.assertNotIn("--strict-mcp-config", command)
                    else:
                        path = Path(env["GEMINI_CLI_SYSTEM_SETTINGS_PATH"])
                        server = json.loads(path.read_text())["mcpServers"]["topic_tmux"]
                        self.assertEqual(server["args"][-1], "${TMUX_AGENT_SESSION}")
                        self.assertEqual(env["TMUX_AGENT_SESSION"], "$7")
                        self.assertEqual(env["TMUX_AGENT_SOCKET"], '/tmp/a $socket')
                        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
                if name == "gemini":
                    self.assertFalse(path.exists())

    def test_gemini_preserves_settings_and_cleans_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "settings.json"
            original = {"security": {"folderTrust": {"enabled": True}},
                "mcpServers": {"other": {"command": "other-server"}},
                "admin": {"mcp": {"enabled": True}}}
            source.write_text(json.dumps(original))
            with self.assertRaisesRegex(RuntimeError, "simulated"):
                with m.configured_agent("gemini", [], root / "tmux", "/tmp/socket", "$0", {},
                        {"GEMINI_CLI_SYSTEM_SETTINGS_PATH": str(source)}) as (_, env):
                    path = Path(env["GEMINI_CLI_SYSTEM_SETTINGS_PATH"])
                    merged = json.loads(path.read_text())
                    self.assertEqual(merged["security"], original["security"])
                    self.assertEqual(merged["admin"], original["admin"])
                    self.assertEqual(merged["mcpServers"]["other"], original["mcpServers"]["other"])
                    raise RuntimeError("simulated")
            self.assertFalse(path.exists())
            self.assertEqual(json.loads(source.read_text()), original)

    def test_custom_client_configuration(self):
        adapters = {"other-agent": {"args": ["--mcp", "{mcp_config_file}"],
            "env": {"MY_MCP_JSON": "{mcp_config}"}}}
        m.check_adapter("other-agent", adapters)
        with m.configured_agent("other-agent", ["resume"], root / "tmux", "/tmp/socket", "$2", adapters, {}) as (command, env):
            path = Path(command[2])
            self.assertEqual(json.loads(path.read_text()), json.loads(env["MY_MCP_JSON"]))
            self.assertEqual(command[-1], "resume")
        self.assertFalse(path.exists())
        for adapters in ({}, {"other-agent": {"args": "bad"}}, {"other-agent": {"env": {"A": 2}}}):
            with self.assertRaises(m.ContextError):
                m.check_adapter("other-agent", adapters)

    def test_mcp_validation(self):
        context = {"session_exists": True, "home_session_id": "$0"}
        result = subprocess.CompletedProcess([], 0, json.dumps({"id": 2, "result": {"structuredContent": context}}), "")
        with patch.object(m.subprocess, "run", return_value=result):
            m.verify_mcp(root / "tmux", "/tmp/socket", "$0")
            with self.assertRaises(m.ContextError):
                m.verify_mcp(root / "tmux", "/tmp/socket", "$1")
        with patch.object(m.subprocess, "run", side_effect=subprocess.TimeoutExpired("tmux", 10)):
            with self.assertRaises(m.ContextError):
                m.verify_mcp(root / "tmux", "/tmp/socket", "$0")

    def test_inside_does_not_create_session(self):
        with patch.dict(os.environ, {"TMUX": "/tmp/socket,123,0"}), \
                patch.object(m, "custom_adapters", return_value={}), \
                patch.object(m.shutil, "which", return_value="/bin/codex"), \
                patch.object(m, "find_tmux", return_value=root / "tmux"), \
                patch.object(m, "inside", return_value=17) as inside, \
                patch.object(m.os, "execv") as execute:
            self.assertEqual(m.main(["codex", "resume", "--last"]), 17)
            inside.assert_called_once_with("/bin/codex", ["resume", "--last"], root / "tmux", {})
            execute.assert_not_called()


    def test_installed_launch_end_to_end(self):
        # A fake tmux provides the socket boundary, while the real launcher
        # creates the topic command, re-enters and configures each agent.
        import shutil
        with tempfile.TemporaryDirectory(prefix="tmux-agent-e2e-") as tmp:
            directory = Path(tmp)
            project = directory / "project with spaces"
            project.mkdir()
            for name in ("tmux-agent", "codex-topic"):
                shutil.copy2(root / "scripts" / name, directory / name)
            fake_tmux = directory / "tmux"
            fake_tmux.write_text("""#!/usr/bin/env python3
import json,os,subprocess,sys
args=sys.argv[1:]
if '-L' in args:
    env=dict(os.environ,TMUX='/tmp/fake-socket,123,0',TMUX_PANE='%0')
    sys.exit(subprocess.call(args[args.index('--')+1:],cwd=args[args.index('-c')+1],env=env))
if 'display-message' in args:
    print('@0' if '#{window_id}' in args else '123')
elif 'show-options' in args:
    print('#{session_name}:#{window_index} #{window_name}')
elif args[2] in ('rename-window','set-window-option','select-pane','set-option','set-hook'):
    pass
elif 'list-panes' in args:
    print('$0\\t%0')
elif '-M' in args:
    sys.stdin.read()
    print(json.dumps({'id':2,'result':{'structuredContent':{'session_exists':True,'home_session_id':'$0'}}}))
else:
    sys.exit(2)
""")
            fake_tmux.chmod(0o755)
            agent_source = """#!/usr/bin/env python3
import json,os,sys
from pathlib import Path
output={'cwd':os.getcwd(),'args':sys.argv[1:]}
if Path(sys.argv[0]).name=='gemini':
    output['settings']=json.loads(Path(os.environ['GEMINI_CLI_SYSTEM_SETTINGS_PATH']).read_text())
    output['session']=os.environ['TMUX_AGENT_SESSION']
Path(os.environ['AGENT_TEST_OUTPUT']).write_text(json.dumps(output))
"""
            settings = directory / "settings.json"
            settings.write_text('{}')
            for name in ("codex", "claude", "gemini"):
                executable = directory / name
                executable.write_text(agent_source)
                executable.chmod(0o755)
                output = directory / (name + '.json')
                environment = dict(os.environ, PATH=str(directory) + os.pathsep + os.environ['PATH'],
                    SHELL='/bin/true', AGENT_TEST_OUTPUT=str(output),
                    XDG_CONFIG_HOME=str(directory), GEMINI_CLI_SYSTEM_SETTINGS_PATH=str(settings))
                environment.pop('TMUX', None)
                environment.pop('TMUX_PANE', None)
                arguments = ['resume', 'a "quote"', '$(touch NEVER)', '']
                result = subprocess.run([str(directory / 'tmux-agent'), name, *arguments],
                    cwd=project, env=environment, capture_output=True, text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(output.exists(), result.stderr)
                actual = json.loads(output.read_text())
                self.assertEqual(actual['cwd'], str(project))
                self.assertEqual(actual['args'][-len(arguments):], arguments)
                self.assertFalse((project / 'NEVER').exists())
                if name == 'gemini':
                    self.assertEqual(actual['session'], '$0')
                    self.assertIn('topic_tmux', actual['settings']['mcpServers'])


if __name__ == "__main__":
    unittest.main()
