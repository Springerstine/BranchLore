#!/usr/bin/env python3
"""Default MCP surface, freshness while indexing, and the local usage log."""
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

    def session(self, calls, *flags):
        requests = HANDSHAKE + [{"jsonrpc": "2.0", "id": i + 1, "method": method, "params": params}
                                for i, (method, params) in enumerate(calls)]
        command = [str(EXE), "mcp", "--root", str(self.root), "--state-dir", str(self.state), *flags]
        result = subprocess.run(command, capture_output=True, timeout=60, text=True,
                                input="".join(json.dumps(r) + "\n" for r in requests))
        self.assertEqual(result.returncode, 0, result.stderr)
        replies = {reply["id"]: reply for reply in map(json.loads, result.stdout.splitlines())}
        return replies[0], [replies[i + 1] for i in range(len(calls))]

    def test_default_tools_and_instructions(self):
        start, (listed,) = self.session([("tools/list", {})])
        names = {tool["name"] for tool in listed["result"]["tools"]}
        self.assertEqual(names, {"task_context", "outline", "impact", "search", "architecture"})
        self.assertIn("task_context", start["result"]["instructions"])
        packet = json.loads(self.session([("tools/call", {"name": "task_context", "arguments": {"query": "needle"}})])[1][0]
                            ["result"]["content"][0]["text"])
        self.assertTrue(packet.get("definitions") or packet.get("matches") or packet.get("symbols") or packet)
        outline = json.loads(self.session([("tools/call", {"name": "outline", "arguments": {"path": "app.py"}})])[1][0]
                             ["result"]["content"][0]["text"])
        self.assertEqual(outline["path"], "app.py")
        search = json.loads(self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
                            ["result"]["content"][0]["text"])
        self.assertTrue(search["lines"])
        refused = self.session([("tools/call", {"name": "context", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(refused["error"]["data"]["error"], "invalid_tool")

    def test_changed_bytes_are_not_hidden_by_a_baked_index(self):
        first = json.loads(self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_one"}})])[1][0]
                           ["result"]["content"][0]["text"])
        self.assertIn("alpha_one", json.dumps(first))
        self.write("app.py", "def needle():\n    return 'alpha_two'\n")
        second = self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_two"}})])[1][0]
        self.assertEqual(second["result"]["index_status"], "ready")
        text = second["result"]["content"][0]["text"]
        self.assertIn("alpha_two", text)
        self.assertNotIn("alpha_one", text)

    def test_in_progress_flag_and_single_writer(self):
        status = Path(self.state) / "index.status"
        status.write_text("in_progress\n")
        self.write("app.py", "def needle():\n    return 'alpha_three'\n")
        indexer = subprocess.Popen(self.command("index"), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        reply = self.session([("tools/call", {"name": "search", "arguments": {"task": "alpha_three"}})])[1][0]
        indexer.communicate(timeout=30)
        self.assertEqual(reply["result"]["index_status"], "in_progress")
        self.assertIn("alpha_three", reply["result"]["content"][0]["text"])
        status.write_text("ready\n")
        again = self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])[1][0]
        self.assertEqual(again["result"]["index_status"], "ready")
        self.cli("status")

    def test_usage_log_has_no_file_contents(self):
        self.session([("tools/call", {"name": "search", "arguments": {"task": "needle"}})])
        log = Path(self.state) / "mcp-usage.jsonl"
        self.assertTrue(log.is_file())
        text = log.read_text()
        self.assertNotIn("alpha_one", text)
        row = json.loads(text.splitlines()[-1])
        self.assertEqual(set(row), {"tool", "bytes", "duration_ms", "freshness"})
        self.assertEqual(row["tool"], "search")
        summary = self.cli("usage")
        self.assertTrue(summary["recent"])
        self.assertNotIn("alpha_one", json.dumps(summary))


if __name__ == "__main__":
    unittest.main()
