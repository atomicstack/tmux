#!/usr/bin/env python3
"""Check topic selection and Codex's actual parsing of per-run MCP settings."""
import importlib.machinery
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import unittest

root = Path(__file__).resolve().parents[1]
loader = importlib.machinery.SourceFileLoader("codex_topic", str(root / "scripts/codex-topic"))
spec = importlib.util.spec_from_loader(loader.name, loader)
module = importlib.util.module_from_spec(spec)
loader.exec_module(module)


class TopicTests(unittest.TestCase):
    def fixture(self, pid="123", memberships="$0\t%0\n$1\t%1\n"):
        def run(command, text):
            self.assertTrue(text)
            self.assertEqual(command[:3], [str(root / "tmux"), "-S", '/tmp/a "quoted" socket'])
            return pid if command[3] == "display-message" else memberships
        return run

    def test_correct_topic(self):
        environment = {"TMUX": '/tmp/a "quoted" socket,123,0', "TMUX_PANE": "%0"}
        self.assertEqual(module.context(root / "tmux", environment, self.fixture()),
            ('/tmp/a "quoted" socket', "$0"))

    def test_ambiguous_or_stale_context(self):
        environment = {"TMUX": '/tmp/a "quoted" socket,123,0', "TMUX_PANE": "%0"}
        for runner in [self.fixture(pid="999"), self.fixture(memberships="$1\t%0\n"),
                self.fixture(memberships="$0\t%0\n$1\t%0\n")]:
            with self.assertRaises(module.ContextError):
                module.context(root / "tmux", environment, runner)
        with self.assertRaises(module.ContextError):
            module.context(root / "tmux", {}, self.fixture())

    def test_codex_configuration(self):
        arguments = module.codex_arguments(root / "tmux", '/tmp/a "quoted" socket', "$7", ["resume"])
        self.assertEqual(arguments[-1], "resume")
        config = {}
        for index in range(0, len(arguments) - 1, 2):
            self.assertEqual(arguments[index], "-c")
            key, value = arguments[index + 1].split("=", 1)
            config[key.removeprefix("mcp_servers.topic_tmux.")] = json.loads(value)
        self.assertEqual(config["args"], ["-S", '/tmp/a "quoted" socket', "-N", "-M", "-t", "$7"])
        if shutil.which("codex"):
            result = subprocess.run(["codex", *arguments[:-1], "mcp", "get", "topic_tmux", "--json"],
                capture_output=True, text=True, check=True, timeout=15)
            actual = json.loads(result.stdout)
            self.assertEqual(actual["transport"]["args"], config["args"])
            self.assertEqual(actual["transport"]["command"], str(root / "tmux"))
            self.assertEqual(actual["tool_timeout_sec"], 330.0)


if __name__ == "__main__":
    unittest.main()
