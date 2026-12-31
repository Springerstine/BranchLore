#!/usr/bin/env python3
"""MCP search paging: ranked page 1, omitted rows, lossless more, stale and bad handles."""
import json
import os
import subprocess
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
        cases = {
            "not-a-handle": "invalid_arguments",
            snapshot + ":zzzzzzzz:" + offset: "invalid_arguments",
            snapshot + ":" + tag + ":999999": "invalid_arguments",
            snapshot[:-1] + ":" + tag + ":" + offset: "invalid_arguments",
            first["more"] + ":extra": "invalid_arguments",
            snapshot + ":" + tag + ":-1": "invalid_arguments",
            snapshot + ":" + tag + ":999999999999999999999": "invalid_arguments",
        }
        for handle, expected in cases.items():
            error = self.default_search_error("needle_page", more=handle)
            self.assertEqual(error, expected, handle)
        other = self.default_search_error("other_task_words", more=first["more"])
        self.assertEqual(other, "invalid_arguments")
        flipped = snapshot[:-1] + ("0" if snapshot[-1] != "0" else "1")
        tampered = flipped + ":" + tag + ":" + offset
        self.assertEqual(self.default_search_error("needle_page", more=tampered), "stale_handle")

    def test_empty_results_are_complete(self):
        self.write("src/rank.cpp", "int unrelated() { return 0; }\n")
        self.cli("index")
        packet = self.default_search("zz_no_such_token_zz")
        self.assertEqual(packet.get("rows"), [], packet)
        self.assertIs(packet.get("complete"), True, packet)
        self.assertNotIn("more", packet)

    def test_oversized_row_is_skipped_and_later_rows_remain(self):
        huge = "needle_huge " + ("x" * 4080)
        self.write("src/a.cpp", "int small_before() { return 1; } // needle_huge\n")
        self.write("src/b.cpp", huge + "\n")
        self.write("src/c.cpp", "int small_after() { return 2; } // needle_huge\n")
        self.cli("index")
        seen = []
        packet = self.default_search("needle_huge")
        pages = 0
        skip_omitted = None
        while True:
            pages += 1
            self.assertLessEqual(pages, 10, packet)
            rows = collect_rows(packet)
            seen.extend(rows)
            texts_on_page = [row[2] for row in rows]
            if any(len(text) > 4096 for text in texts_on_page):
                self.fail(packet)
            huge_on_page = any(text.startswith("needle_huge ") and len(text) > 4000 for text in texts_on_page)
            if not huge_on_page and packet.get("omitted", 0) >= 1:
                skip_omitted = packet.get("omitted")
            if packet.get("complete") is True:
                self.assertNotIn("more", packet)
                break
            packet = self.default_search("needle_huge", more=packet["more"])
        texts = [row[2] for row in seen]
        self.assertTrue(any("small_before" in text for text in texts), seen)
        self.assertTrue(any("small_after" in text for text in texts), seen)
        self.assertFalse(any(text.startswith("needle_huge ") and len(text) > 4000 for text in texts), seen)
        self.assertIsNotNone(skip_omitted, packet)
        self.assertGreaterEqual(skip_omitted, 1, packet)
        self.assertEqual(packet.get("omitted"), 1, packet)

    def test_entry_word_cap_defers_rows(self):
        for i in range(8):
            self.write(f"src/file_{i}.cpp", f"int entry_hit_{i}() {{ return {i}; }} // needle_entry entry\n")
        self.cli("index")
        first = self.default_search("needle_entry entry")
        self.assertTrue(first.get("rows"), first)
        seen = collect_rows(first)
        packet = first
        pages = 0
        while packet.get("complete") is not True:
            pages += 1
            self.assertLessEqual(pages, 20, packet)
            self.assertTrue(packet.get("more"), packet)
            packet = self.default_search("needle_entry entry", more=packet["more"])
            seen.extend(collect_rows(packet))
        paths = {row[0] for row in seen}
        self.assertGreaterEqual(len(paths), 8, seen)
        self.assertEqual(len(seen), len(set(seen)), seen)

    def test_changed_query_parameters_reject_more(self):
        self.fill_matches()
        self.write("lib/rank.cpp", "int lib_page() { return 1; } // needle_page\n")
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        subprocess.check_output(
            ["git", "--no-pager", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
             "-c", "core.hooksPath=/dev/null", "init", "-q", "--template=", "-b", "main"],
            env=env, cwd=self.root, timeout=5)
        subprocess.check_output(["git", "add", "."], env=env, cwd=self.root, timeout=5)
        subprocess.check_output(
            ["git", "--no-pager", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
             "-c", "core.hooksPath=/dev/null", "commit", "-qm", "seed"],
            env=env, cwd=self.root, timeout=5)
        self.cli("index")
        first = self.default_search("needle_page")
        self.assertTrue(first.get("more"), first)
        self.assertEqual(
            self.default_search_error("needle_page", since="HEAD", more=first["more"]),
            "invalid_arguments",
        )
        compact = self.compact_search("needle_page", scope="src")
        self.assertTrue(compact.get("more"), compact)
        self.assertEqual(
            self.compact_search_error("needle_page", scope="lib", more=compact["more"]),
            "invalid_arguments",
        )
        self.assertEqual(
            self.compact_search_error("needle_page", scope="src", around=1, more=compact["more"]),
            "invalid_arguments",
        )

    def test_around_fallback_pages_keep_the_query_tag(self):
        pad = "y" * 200
        for i in range(80):
            self.write(
                f"src/win_{i:02d}.cpp",
                f"{pad}\nint around_hit_{i}() {{ return {i}; }} // needle_around {('x' * 40)}\n{pad}\n",
            )
        self.cli("index")
        packet = self.compact_search("needle_around", around=1)
        first_rows = collect_rows(packet)
        self.assertTrue(first_rows, packet)
        self.assertTrue(all("\n" not in row[2] for row in first_rows), packet)
        self.assertTrue(packet.get("more"), packet)
        seen = list(first_rows)
        pages = 0
        while packet.get("complete") is not True:
            pages += 1
            self.assertLessEqual(pages, 40, packet)
            self.assertTrue(packet.get("more"), packet)
            packet = self.compact_search("needle_around", around=1, more=packet["more"])
            seen.extend(collect_rows(packet))
        self.assertGreater(pages, 0)
        self.assertIs(packet.get("complete"), True, packet)
        self.assertEqual(len(seen), len(set(seen)), seen)
        texts = [row[2] for row in seen]
        for i in range(80):
            self.assertTrue(any(f"around_hit_{i}" in text for text in texts), i)

    def test_cli_search_rejects_more(self):
        self.fill_matches()
        first = self.default_search("needle_page")
        self.cli("context", "--task", "needle_page", "--compact", "--more", first["more"],
                 error="invalid_arguments")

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

    def compact_mcp_reply(self, name, **arguments):
        requests = [
            {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": arguments}},
        ]
        result = __import__("subprocess").run(
            [str(self.exe), "mcp", "--compact", "--root", str(self.root), "--state-dir", str(self.state)],
            capture_output=True, timeout=60, text=True,
            input="".join(json.dumps(row) + "\n" for row in requests),
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout.splitlines()[-1])

    def compact_search(self, task, **arguments):
        reply = self.compact_mcp_reply("search", task=task, **arguments)
        self.assertIn("result", reply, reply)
        return json.loads(reply["result"]["content"][0]["text"])

    def compact_search_error(self, task, **arguments):
        reply = self.compact_mcp_reply("search", task=task, **arguments)
        self.assertIn("error", reply, reply)
        return reply["error"]["data"]["error"]

    def search_paths(self, task, **arguments):
        paths = []
        more = None
        for _ in range(20):
            packet = self.default_search(task, **arguments, **({"more": more} if more else {}))
            for row in collect_rows(packet):
                if row[0] not in paths:
                    paths.append(row[0])
            more = packet.get("more")
            if not more:
                return paths, packet
        self.fail("search more did not finish")

    def compact_paths(self, task, **arguments):
        paths = []
        more = None
        packet = None
        for _ in range(20):
            packet = self.compact_search(task, **arguments, **({"more": more} if more else {}))
            for row in collect_rows(packet):
                if row[0] not in paths:
                    paths.append(row[0])
            more = packet.get("more")
            if not more:
                return paths, packet
        self.fail("compact search more did not finish")

    def test_reexport_rows_respect_scope(self):
        self.write("src/parse.ts", "export function parseUrl(value: string) {\n  return value;\n}\n")
        self.write("src/index.ts", 'export * from "./parse";\n')
        self.write("lib/other.ts", "export function other() {\n  return 1;\n}\n")
        self.write("lib/index.ts", 'export * from "./other";\n')
        self.cli("index")
        src_paths, _ = self.compact_paths("parseUrl", scope="src")
        self.assertIn("src/index.ts", src_paths)
        self.assertIn("src/parse.ts", src_paths)
        lib_paths, lib_packet = self.compact_paths("parseUrl", scope="lib")
        self.assertNotIn("src/index.ts", lib_paths, lib_packet)
        self.assertNotIn("src/parse.ts", lib_paths, lib_packet)

    def test_reexport_rows_respect_since_only(self):
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        git = ["git", "--no-pager", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
               "-c", "core.hooksPath=/dev/null"]
        subprocess.check_output(git + ["init", "-q", "--template=", "-b", "main"], env=env, cwd=self.root, timeout=5)
        self.write("src/parse.ts", "export function parseUrl(value: string) {\n  return value;\n}\n")
        self.write("src/index.ts", 'export * from "./parse";\n')
        subprocess.check_output(["git", "add", "."], env=env, cwd=self.root, timeout=5)
        subprocess.check_output(git + ["commit", "-qm", "seed"], env=env, cwd=self.root, timeout=5)
        self.write("src/parse.ts", "export function parseUrl(value: string) {\n  return value.trim();\n}\n")
        self.cli("index")
        paths, packet = self.search_paths("parseUrl", since="HEAD", since_mode="only")
        self.assertIn("src/parse.ts", paths, packet)
        self.assertNotIn("src/index.ts", paths, packet)


if __name__ == "__main__":
    unittest.main()
