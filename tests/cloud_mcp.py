#!/usr/bin/env python3
"""Default MCP surface, freshness while indexing, and the local usage log."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

from support import EXE, ProjectTest


HANDSHAKE = [
    {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
        "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "cloud", "version": "1"}}},
    {"jsonrpc": "2.0", "method": "notifications/initialized"},
]


class CloudMcp(ProjectTest):
    def setUp(self):
        super().setUp()
        self.write("app.py", "def needle():\n    return 'alpha_one'\n")
        self.cli("index")

    def project_dir(self):
        digest = hashlib.sha256(str(self.root.resolve()).encode()).hexdigest()
        path = Path(self.state) / digest
        self.assertTrue(path.is_dir(), path)
        return path

    def session(self, calls, *flags):
        requests = HANDSHAKE + [{"jsonrpc": "2.0", "id": i + 1, "method": method, "params": params}
                                for i, (method, params) in enumerate(calls)]
        command = [str(EXE), "mcp", "--root", str(self.root), "--state-dir", str(self.state), *flags]
        result = subprocess.run(command, capture_output=True, timeout=60, text=True,
                                input="".join(json.dumps(r) + "\n" for r in requests))
        self.assertEqual(result.returncode, 0, result.stderr)
        replies = {reply["id"]: reply for reply in map(json.loads, result.stdout.splitlines())}
        return replies[0], [replies[i + 1] for i in range(len(calls))]

    def packet(self, reply):
        return json.loads(reply["result"]["content"][0]["text"])

    def test_default_tools_and_instructions(self):
        start, (listed,) = self.session([("tools/list", {})])
        names = {tool["name"] for tool in listed["result"]["tools"]}
        self.assertEqual(names, {"task_context", "outline", "impact", "search", "architecture"})
        self.assertIn("task_context", start["result"]["instructions"])
        self.assertIn("outline", start["result"]["instructions"])
        packet = self.packet(self.session([("tools/call", {"name": "task_context", "arguments": {"query": "needle"}})])[1][0])
        self.assertTrue(packet.get("definitions"))
        self.assertTrue(any(item.get("name") == "needle" for item in packet["definitions"]))
        outline = self.packet(self.session([("tools/call", {"name": "outline", "arguments": {"path": "app.py"}})])[1][0])
        self.assertEqual(outline["path"], "app.py")
        self.assertIn("needle", json.dumps(outline))
        search = self.packet(self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0])
        rows = search.get("rows") or search.get("lines")
        self.assertTrue(rows)
        self.assertIn("needle", json.dumps(search))
        impact = self.packet(self.session([("tools/call", {"name": "impact", "arguments": {"symbol": "needle"}})])[1][0])
        self.assertTrue(impact)
        architecture = self.packet(self.session([("tools/call", {"name": "architecture", "arguments": {}})])[1][0])
        self.assertEqual(architecture["schema_version"], 1)
        refused = self.session([("tools/call", {"name": "context", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(refused["error"]["data"]["error"], "invalid_tool")
        self.assertIn("--mcp-full", refused["error"]["message"])

    def test_mcp_full_and_compact_surfaces(self):
        start, (listed,) = self.session([("tools/list", {})], "--mcp-full")
        names = {tool["name"] for tool in listed["result"]["tools"]}
        self.assertIn("context", names)
        self.assertIn("expand", names)
        self.assertIn("outline", names)
        self.assertIn("architecture", names)
        self.assertNotIn("search", names)
        packet = self.packet(self.session([("tools/call", {"name": "context", "arguments": {"task": "needle"}})], "--mcp-full")[1][0])
        self.assertIn("needle", json.dumps(packet))
        compact_start, (compact_listed,) = self.session([("tools/list", {})], "--compact")
        self.assertEqual([tool["name"] for tool in compact_listed["result"]["tools"]], ["search"])
        self.assertIn("search", compact_start["result"]["instructions"])
        self.assertNotIn("task_context", compact_start["result"]["instructions"])
        refused = self.session([("tools/call", {"name": "task_context", "arguments": {"query": "needle"}})], "--compact")[1][0]
        self.assertEqual(refused["error"]["data"]["error"], "invalid_tool")
        self.assertIn("--compact", refused["error"]["message"])
        self.assertNotIn("--mcp-full", refused["error"]["message"])

    def test_changed_bytes_are_not_hidden_by_a_baked_index(self):
        first = self.packet(self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_one"}})])[1][0])
        self.assertIn("alpha_one", json.dumps(first))
        self.write("app.py", "def needle():\n    return 'alpha_two'\n")
        second = self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_two"}})])[1][0]
        self.assertEqual(second["result"]["index_status"], "ready")
        text = second["result"]["content"][0]["text"]
        self.assertIn("alpha_two", text)
        self.assertNotIn("alpha_one", text)

    def test_missing_status_is_stale_and_dead_indexer_is_not_in_progress(self):
        status = self.project_dir() / "index.status"
        status.unlink()
        missing = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(missing["result"]["index_status"], "stale")
        self.assertIn("index_status=stale", missing["result"]["content"][1]["text"])
        status.write_text("in_progress\n")
        (self.project_dir() / "index.pid").write_text("999999\n")
        dead = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(dead["result"]["index_status"], "stale")
        self.cli("index")
        ready = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(ready["result"]["index_status"], "ready")

    def test_in_progress_flag_and_single_writer(self):
        proj = self.project_dir()
        holder = subprocess.Popen(["sleep", "30"])
        self.addCleanup(lambda: holder.poll() is None and holder.kill())
        (proj / "index.pid").write_text(f"{holder.pid}\n")
        (proj / "index.status").write_text("in_progress\n")
        reply = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(reply["result"]["index_status"], "in_progress")
        self.assertIn("index_status=in_progress", reply["result"]["content"][1]["text"])
        self.assertIn("needle", reply["result"]["content"][0]["text"])
        holder.kill()
        holder.wait(timeout=5)
        (proj / "index.pid").unlink()
        lock_path = proj / "index.lock"
        lock = open(lock_path, "a+")
        self.addCleanup(lock.close)
        if os.name != "nt":
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX)
        holder = subprocess.Popen(["sleep", "30"])
        self.addCleanup(lambda: holder.poll() is None and holder.kill())
        (proj / "index.pid").write_text(f"{holder.pid}\n")
        (proj / "index.status").write_text("in_progress\n")
        self.write("app.py", "def needle():\n    return 'alpha_three'\n")
        overlap = self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_three"}})])[1][0]
        self.assertEqual(overlap["result"]["index_status"], "in_progress")
        self.assertIn("index_status=in_progress", overlap["result"]["content"][1]["text"])
        self.assertIn("alpha_three", overlap["result"]["content"][0]["text"])
        indexer = subprocess.run(self.command("index"), capture_output=True, timeout=30)
        self.assertEqual(indexer.returncode, 0, indexer.stderr)
        self.assertEqual((proj / "index.status").read_text().strip(), "in_progress")
        holder.kill()
        holder.wait(timeout=5)
        if os.name != "nt":
            fcntl.flock(lock, fcntl.LOCK_UN)
        self.cli("index")
        again = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(again["result"]["index_status"], "ready")
        self.cli("status")

    def test_usage_log_has_no_file_contents(self):
        self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])
        log = self.project_dir() / "mcp-usage.jsonl"
        self.assertTrue(log.is_file())
        self.assertFalse((Path(self.state) / "mcp-usage.jsonl").exists())
        text = log.read_text()
        self.assertNotIn("alpha_one", text)
        row = json.loads(text.splitlines()[-1])
        self.assertEqual(set(row), {"tool", "bytes", "duration_ms", "freshness"})
        self.assertEqual(row["tool"], "search")
        rotated = self.project_dir() / "mcp-usage.jsonl.1"
        rotated.write_text(json.dumps({"tool": "outline", "bytes": 12, "duration_ms": 4.0, "freshness": "ready"}) + "\n")
        summary = self.cli("usage")
        self.assertTrue(summary["recent"])
        self.assertGreaterEqual(summary["summary"]["calls"], 2)
        self.assertIn("search", summary["summary"]["by_tool"])
        self.assertIn("outline", summary["summary"]["by_tool"])
        self.assertIn("duration_ms_p50", summary["summary"])
        self.assertIn("duration_ms_p95", summary["summary"])
        self.assertNotIn("alpha_one", json.dumps(summary))
        log.write_text("not-json\n")
        self.cli("usage", error="usage_malformed")
        log.unlink()
        log.symlink_to(self.root / "app.py")
        self.cli("usage", error="usage_unreadable")

    def test_initialize_returns_the_health_note(self):
        (self.project_dir() / "health.txt").write_text("index_failed\n")
        start, _ = self.session([])
        self.assertIn("BranchLore index failed. Queries still reread file bytes.",
                      start["result"]["instructions"])
        self.assertNotIn("index_failed", start["result"]["instructions"])

    def digest_dir(self, root, state):
        digest = hashlib.sha256(str(Path(root).resolve()).encode()).hexdigest()
        return Path(state) / digest

    def write_stub(self, path, body):
        path.write_text(body)
        path.chmod(0o755)
        return path

    def run_install(self, root, state, binary, *args):
        env = os.environ.copy()
        env.update(BRANCHLORE_ROOT=str(root), BRANCHLORE_STATE_DIR=str(state), BRANCHLORE_BIN=str(binary))
        script = Path(__file__).resolve().parents[1] / ".cursor" / "install-branchlore.sh"
        return subprocess.run(["bash", str(script), *args], capture_output=True, text=True, timeout=30, env=env)

    def test_install_script_health_notes_and_two_projects(self):
        stub = self.write_stub(self.base / "repomem-ok", """#!/bin/sh
if [ "$1" = index ]; then echo '{"ok":true}'; exit 0; fi
if [ "$1" = setup ]; then echo '{"state_ready":true}'; exit 0; fi
exit 1
""")
        missing = self.run_install(self.root, self.base / "state-missing", self.base / "no-such-repomem")
        self.assertEqual(missing.returncode, 0, missing.stderr)
        self.assertEqual((self.digest_dir(self.root, self.base / "state-missing") / "health.txt").read_text().strip(),
                         "missing_binary")

        failed = self.write_stub(self.base / "repomem-fail", """#!/bin/sh
if [ "$1" = index ]; then echo '{"error":"index_failed"}' >&2; exit 1; fi
if [ "$1" = setup ]; then echo '{"state_ready":true}'; exit 0; fi
exit 1
""")
        bad = self.run_install(self.root, self.base / "state-fail", failed)
        self.assertEqual(bad.returncode, 0, bad.stderr)
        self.assertEqual((self.digest_dir(self.root, self.base / "state-fail") / "health.txt").read_text().strip(),
                         "index_failed")

        busy = self.base / "busy-count"
        busy.write_text("0\n")
        retry = self.write_stub(self.base / "repomem-busy", f"""#!/bin/sh
if [ "$1" = index ]; then
  n=$(cat "{busy}")
  n=$((n + 1))
  echo "$n" > "{busy}"
  if [ "$n" -lt 3 ]; then echo '{{"error":"storage_busy"}}' >&2; exit 1; fi
  echo '{{"ok":true}}'
  exit 0
fi
if [ "$1" = setup ]; then echo '{{"state_ready":true}}'; exit 0; fi
exit 1
""")
        retried = self.run_install(self.root, self.base / "state-busy", retry)
        self.assertEqual(retried.returncode, 0, retried.stderr)
        self.assertEqual((self.digest_dir(self.root, self.base / "state-busy") / "index.status").read_text().strip(),
                         "ready")
        self.assertGreaterEqual(int(busy.read_text()), 3)

        root2 = self.base / "root2"
        root2.mkdir()
        (root2 / "other.py").write_text("def other():\n    return 2\n")
        shared = self.base / "state-shared"
        first = self.run_install(self.root, shared, stub)
        second = self.run_install(root2, shared, stub)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(second.returncode, 0, second.stderr)
        dir1 = self.digest_dir(self.root, shared)
        dir2 = self.digest_dir(root2, shared)
        self.assertNotEqual(dir1, dir2)
        self.assertEqual((dir1 / "index.status").read_text().strip(), "ready")
        self.assertEqual((dir2 / "index.status").read_text().strip(), "ready")
        (dir1 / "health.txt").write_text("index_failed\n")
        self.assertFalse((dir2 / "health.txt").exists())
        self.assertFalse((shared / "index.status").exists())
        self.assertFalse((shared / "health.txt").exists())

        background_state = self.base / "state-bg"
        slow = self.write_stub(self.base / "repomem-slow", """#!/bin/sh
if [ "$1" = index ]; then sleep 2; echo '{"ok":true}'; exit 0; fi
if [ "$1" = setup ]; then echo '{"state_ready":true}'; exit 0; fi
exit 1
""")
        started = self.run_install(self.root, background_state, slow, "--background")
        self.assertEqual(started.returncode, 0, started.stderr)
        self.assertEqual((self.digest_dir(self.root, background_state) / "index.status").read_text().strip(),
                         "in_progress")


if __name__ == "__main__":
    unittest.main()
