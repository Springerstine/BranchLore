#!/usr/bin/env python3
"""MCP search paging: ranked page 1, omitted rows, lossless more, stale and bad handles."""
import json
import unittest

from support import ProjectTest


def row_key(row, current):
    if len(row) == 3:
        return (row[0], row[1], row[2])
    return (current, row[0], row[1])


def collect_rows(packet):
    found = []
    current = None
    key = "rows" if "rows" in packet else "lines"
    for row in packet.get(key, []):
        if key == "rows":
            if len(row) == 3:
                current = row[0]
            found.append(row_key(row, current))
        else:
            found.append((row[0], row[1], row[2]))
    return found


class SearchPaging(ProjectTest):
    def fill_matches(self, count=80):
        lines = []
        for i in range(count):
            lines.append(f"int page_rank_{i:03d}() {{ return {i}; }} // needle_page {('x' * 40)}")
        self.write("src/rank.cpp", "\n".join(lines) + "\n")
        self.write("src/other.cpp", "int unrelated() { return 0; }\n")
        self.cli("index")

    def test_page_one_ranks_and_reports_omitted(self):
        self.fill_matches()
        packet = self.default_search("needle_page")
        self.assertTrue(packet.get("rows"), packet)
        self.assertIs(packet.get("complete"), False, packet)
        self.assertGreater(packet.get("omitted", 0), 0, packet)
        self.assertTrue(packet.get("more"), packet)
        self.assertIn("snapshot", packet)
        first = packet["rows"][0]
        self.assertEqual(first[0], "src/rank.cpp", packet)
        self.assertIn("needle_page", first[2], packet)
        blob = json.dumps(packet)
        self.assertNotIn("compact", blob)
        self.assertTrue(blob.startswith("{"), blob)

    def test_more_traverses_every_omitted_row(self):
        self.fill_matches()
        seen = []
        packet = self.default_search("needle_page")
        pages = 0
        while True:
            pages += 1
            self.assertLessEqual(pages, 40, packet)
            seen.extend(collect_rows(packet))
            if packet.get("complete") is True:
                self.assertNotIn("more", packet)
                break
            self.assertIs(packet.get("complete"), False, packet)
            self.assertGreater(packet.get("omitted", 0), 0, packet)
            handle = packet["more"]
            packet = self.default_search("needle_page", more=handle)
        self.assertGreater(pages, 1)
        self.assertEqual(len(seen), len(set(seen)), seen)
        self.assertGreaterEqual(len(seen), 80, seen)
        texts = [row[2] for row in seen]
        for i in range(80):
            self.assertTrue(any(f"page_rank_{i:03d}" in text for text in texts), i)

    def test_stale_handle_after_snapshot_change(self):
        self.fill_matches()
        first = self.default_search("needle_page")
        self.assertTrue(first.get("more"), first)
        self.write("src/rank.cpp", "int page_rank_000() { return 0; } // needle_page changed\n")
        self.cli("index")
        error = self.default_search_error("needle_page", more=first["more"])
        self.assertEqual(error, "stale_handle")

    def test_rejects_malformed_and_tampered_handles(self):
        self.fill_matches()
        first = self.default_search("needle_page")
        self.assertTrue(first.get("more"), first)
        snapshot, tag, offset = first["more"].split(":")
        cases = [
            "not-a-handle",
            snapshot + ":zzzzzzzz:" + offset,
            snapshot + ":" + tag + ":999999",
            snapshot[:-1] + "0:" + tag + ":" + offset,
            first["more"] + ":extra",
            snapshot + ":" + tag + ":-1",
        ]
        for handle in cases:
            error = self.default_search_error("needle_page", more=handle)
            self.assertIn(error, {"invalid_arguments", "stale_handle"}, handle)
        other = self.default_search_error("other_task_words", more=first["more"])
        self.assertEqual(other, "invalid_arguments")
        flipped = snapshot[:-1] + ("0" if snapshot[-1] != "0" else "1")
        tampered = flipped + ":" + tag + ":" + offset
        self.assertEqual(self.default_search_error("needle_page", more=tampered), "stale_handle")

    def default_mcp_reply(self, name, **arguments):
        requests = [
            {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": arguments}},
        ]
        result = __import__("subprocess").run(
            [str(self.exe), "mcp", "--root", str(self.root), "--state-dir", str(self.state)],
            capture_output=True, timeout=60, text=True,
            input="".join(json.dumps(row) + "\n" for row in requests),
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout.splitlines()[-1])

    def default_search(self, task, **arguments):
        reply = self.default_mcp_reply("search", task=task, **arguments)
        self.assertIn("result", reply, reply)
        return json.loads(reply["result"]["content"][0]["text"])

    def default_search_error(self, task, **arguments):
        reply = self.default_mcp_reply("search", task=task, **arguments)
        self.assertIn("error", reply, reply)
        return reply["error"]["data"]["error"]


if __name__ == "__main__":
    unittest.main()
