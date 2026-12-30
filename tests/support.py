"""What the feature tests share: a temporary project, the command line and an MCP session."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


def state_is_private(path):
    """POSIX: no group or other bits. Windows: the directory ACL is checked by the program."""
    if os.name == "nt":
        return path.is_dir()
    return not (path.stat().st_mode & 0o077)

EXE = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else None
REPO = Path(__file__).resolve().parents[1]


class ProjectTest(unittest.TestCase):
    exe = EXE

    def setUp(self):
        self.base = Path(tempfile.mkdtemp(prefix="branchlore-"))
        self.addCleanup(shutil.rmtree, self.base, ignore_errors=True)
        self.root, self.state = self.base / "root", self.base / "state"
        self.root.mkdir()
        # Host Git configuration can name ignore rules or ignore case. Tests that need those files replace this.
        home = self.base / "git-home"
        home.mkdir()
        self._git_env = {key: os.environ.get(key) for key in
                         ("HOME", "XDG_CONFIG_HOME", "GIT_CONFIG_NOSYSTEM", "GIT_CONFIG_GLOBAL", "GIT_CONFIG_COUNT",
                          "GIT_CONFIG_PARAMETERS")}
        os.environ.update(HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"), GIT_CONFIG_NOSYSTEM="1",
                          GIT_CONFIG_GLOBAL=os.devnull)
        os.environ.pop("GIT_CONFIG_COUNT", None)
        os.environ.pop("GIT_CONFIG_PARAMETERS", None)
        self.addCleanup(self._restore_git_env)

    def _restore_git_env(self):
        for key, value in self._git_env.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value

    def write(self, path, text):
        path = self.root / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode() if isinstance(text, str) else text)
        return path

    def command(self, op, *args):
        extra = []
        if op == "mcp" and "--compact" not in args and "--grouped" not in args and "--mcp-full" not in args:
            extra = ["--mcp-full"]
        return [str(self.exe), op, "--root", str(self.root), "--state-dir", str(self.state), *extra, *map(str, args)]

    def run_cli(self, op, *args, **options):
        return subprocess.run(self.command(op, *args), capture_output=True, timeout=60, stdin=subprocess.DEVNULL, **options)

    def cli(self, op, *args, error=None, **options):
        result = self.run_cli(op, *args, **options)
        if error:
            self.assertEqual((result.returncode, result.stdout), (1, b""), result.stderr)
            failure = json.loads(result.stderr)
            self.assertEqual(failure["error"], error, failure)
            return failure
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.endswith(b"\n"))
        return json.loads(result.stdout)

    def bind(self, *calls):
        """Imports what each call means, given as (path, line, symbol, target, target_line)."""
        status = self.cli("status")
        data = {"project": status["project"], "snapshot": status["snapshot"], "producer": "test",
                "calls": [dict(zip(("path", "line", "symbol", "target", "target_line"), call)) for call in calls]}
        (self.base / "calls.json").write_text(json.dumps(data))
        self.cli("import", "--input", self.base / "calls.json")

    def session(self, calls, *flags, timeout=60, **options):
        """Sends every (method, params) after the handshake and returns the replies in order."""
        requests = [{"id": 0, "method": "initialize", "params": {
            "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"method": "notifications/initialized"}]
        requests += [{"id": i + 1, "method": method, "params": params} for i, (method, params) in enumerate(calls)]
        result = subprocess.run(self.command("mcp", *flags), capture_output=True, timeout=timeout, text=True,
                                input="".join(json.dumps({"jsonrpc": "2.0", **r}) + "\n" for r in requests), **options)
        self.assertEqual(result.returncode, 0, result.stderr)
        replies = {reply["id"]: reply for reply in map(json.loads, result.stdout.splitlines())}
        return [replies[i + 1] for i in range(len(calls))]

    def tools(self, *flags):
        reply, = self.session([("tools/list", {})], *flags)
        return {tool["name"]: tool for tool in reply["result"]["tools"]}

    def call(self, name, *flags, error=None, **arguments):
        reply, = self.session([("tools/call", {"name": name, "arguments": arguments})], *flags)
        if error:
            self.assertIn("error", reply, reply)
            self.assertEqual(reply["error"]["data"]["error"], error, reply)
            return reply["error"]
        self.assertIn("result", reply, reply)
        return json.loads(reply["result"]["content"][0]["text"])
