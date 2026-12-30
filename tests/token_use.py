#!/usr/bin/env python3
"""Token-use contracts: keep structure in the budget and drop path-shaped noise."""
import json
import subprocess
import unittest

from support import ProjectTest


def packet_blob(packet):
    return json.dumps(packet, ensure_ascii=False)


def search_paths(packet):
    if "rows" in packet:
        paths = []
        for row in packet["rows"]:
            if isinstance(row, dict):
                paths.append(row["path"])
            elif isinstance(row, list) and row and isinstance(row[0], str):
                paths.append(row[0])
        return paths
    return [row[0] for row in packet.get("lines", [])]


def search_texts(packet):
    texts = []
    if "rows" in packet:
        for row in packet["rows"]:
            if isinstance(row, dict):
                for item in row.get("lines", []):
                    texts.append(item[1] if isinstance(item, list) else item.get("text", ""))
            elif isinstance(row, list):
                texts.append(row[-1] if row else "")
        return texts
    return [row[2] for row in packet.get("lines", [])]


def listed_paths(packet):
    found = []

    def walk(value):
        if isinstance(value, dict):
            if "path" in value and isinstance(value["path"], str):
                found.append(value["path"])
            for item in value.values():
                walk(item)
        elif isinstance(value, list):
            for item in value:
                if isinstance(item, str) and "/" in item:
                    found.append(item)
                else:
                    walk(item)
        elif isinstance(value, str) and "/" in value:
            found.append(value)

    walk(packet)
    return found


class TokenUse(ProjectTest):
    def default_mcp(self, name, **arguments):
        requests = [
            {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": arguments}},
        ]
        result = subprocess.run(
            [str(self.exe), "mcp", "--root", str(self.root), "--state-dir", str(self.state)],
            capture_output=True, timeout=60, text=True,
            input="".join(json.dumps(row) + "\n" for row in requests),
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        reply = json.loads(result.stdout.splitlines()[-1])
        self.assertIn("result", reply, reply)
        return json.loads(reply["result"]["content"][0]["text"])

    def test_architecture_keeps_source_files_before_violation_rows(self):
        for i in range(7):
            self.write(f"src/mod_{i}.py", f"def value_{i}():\n    return {i}\n")
        links = "\n".join(f"[missing](docs/absent_{i:02d}.md)" for i in range(40))
        self.write("docs/guide.md", "# Guide\n\n" + links + "\n")
        self.cli("index")
        packet = self.call("architecture")
        blob = packet_blob(packet)
        for i in range(7):
            self.assertIn(f"src/mod_{i}.py", blob, packet)
        violations = packet.get("violations")
        counted = False
        if isinstance(violations, dict):
            counted = all(isinstance(v, int) for v in violations.values()) and violations
        elif isinstance(violations, list) and violations:
            counted = all(isinstance(item, dict) and "count" in item and "path" not in item for item in violations)
        elif isinstance(packet.get("violation_counts"), dict):
            counted = True
        self.assertTrue(counted, packet)

    def test_overview_modules_reject_url_fragments(self):
        self.write("README.md", "# Kit\n\nSee //a//b// and /a/b/ plus src/core/.\n")
        self.write("src/core/app.py", "def run():\n    return 1\n")
        self.write("src/util.py", "VALUE = 1\n")
        packet = self.cli("task_context", "--query", "architecture overview subsystems")
        modules = packet.get("modules") or []
        self.assertTrue(modules, packet)
        for item in modules:
            self.assertFalse(str(item).startswith("/"), modules)
            self.assertNotIn("//", str(item), modules)

    def test_entry_row_keeps_dispatch_and_install_script(self):
        lines = ["#include <cstring>", ""]
        lines += [f"int pad_{i}() {{ return {i}; }}" for i in range(48)]
        lines += [
            'int dispatch(const char* op) {',
            '    if (std::strcmp(op, "serve") == 0) return 1;',
            "    return 0;",
            "}",
            "int main() {",
            '    return dispatch("serve");',
            "}",
        ]
        self.write("src/main.cpp", "\n".join(lines) + "\n")
        self.write("install-demo.sh", "#!/bin/sh\necho installing demo\n")
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        packet = self.cli("task_context", "--query", "CMakeLists entry point")
        rows = [row for row in packet.get("files", []) if row.get("path") == "src/main.cpp"]
        self.assertTrue(rows, packet)
        self.assertIn('std::strcmp(op, "serve")', rows[0].get("text", ""), rows[0])
        paths = [row.get("path") for row in packet.get("files", [])]
        self.assertIn("install-demo.sh", paths, packet)

    def test_symbol_query_lists_reexport_barrel(self):
        self.write("src/parse.ts", "export function parseUrl(value: string) {\n  return value;\n}\n")
        self.write("src/index.ts", 'export * from "./parse";\n')
        packet = self.cli("task_context", "--query", "parseUrl")
        blob = packet_blob(packet)
        self.assertIn("src/index.ts", blob, packet)

    def test_impact_lists_related_test_and_ranks_certain_caller(self):
        self.write("src/flow.py", "def settle(value):\n    return value\n")
        self.write("src/app.py", "from src.flow import settle\n\ndef run():\n    return settle(1)\n")
        self.write("src/other.py", "def run(obj):\n    return obj.settle(2)\n")
        self.write("tests/check_flow.py", "from src.flow import settle\n\ndef test_ok():\n    assert settle(1) == 1\n")
        self.cli("index")
        self.bind(("src/app.py", 4, "settle", "src/flow.py", 1))
        packet = self.cli("impact", "--symbol", "settle", "--path", "src/flow.py", "--budget-bytes", "16384")
        tests = packet.get("tests") or []
        listed = [row if isinstance(row, str) else row.get("path") for row in tests]
        self.assertIn("tests/check_flow.py", listed, packet)
        callers = packet.get("callers") or []
        certain = [i for i, row in enumerate(callers) if row.get("certainty") == "certain" or row.get("reason") == "approved_import"]
        weak = [i for i, row in enumerate(callers) if row.get("reason") == "unknown_receiver"]
        self.assertTrue(certain, packet)
        self.assertTrue(weak, packet)
        self.assertLess(min(certain), min(weak), packet)

    def test_over_budget_definitions_keep_every_path(self):
        body = "".join(
            f"def match_{i:02d}():\n    payload = '{'x' * 180}'\n    return payload\n\n" for i in range(24)
        )
        self.write("many.py", body)
        packet = self.cli("task_context", "--query", "match")
        blob = packet_blob(packet)
        for i in range(24):
            self.assertIn("many.py", blob)
            rows = packet.get("definitions") or []
            self.assertTrue(
                any(row.get("path") == "many.py" and row.get("name") == f"match_{i:02d}" for row in rows)
                or f"match_{i:02d}" in blob,
                packet,
            )
        paths = [row.get("path") for row in packet.get("definitions") or []]
        self.assertEqual(paths.count("many.py"), 24, packet)

    def test_mcp_search_writes_each_path_once(self):
        self.write("src/a.py", "\n".join(f"token_alpha = {i}" for i in range(6)) + "\n")
        self.write("src/b.py", "\n".join(f"token_alpha = {i}" for i in range(6)) + "\n")
        self.cli("index")
        packet = self.default_mcp("search", task="token_alpha")
        blob = packet_blob(packet)
        self.assertEqual(blob.count("src/a.py"), 1, packet)
        self.assertEqual(blob.count("src/b.py"), 1, packet)
        texts = "\n".join(search_texts(packet))
        self.assertIn("token_alpha", texts, packet)

    def test_search_skips_readme_file_lists(self):
        generated = "generated/" + ("bundle_" * 8) + "out.js"
        self.write("README.md", f"# widgetkit\n\nGenerated files: {generated}, dist/app.js, dist/vendor.js\n")
        self.write("package.json", '{\n  "name": "widgetkit",\n  "main": "src/index.js"\n}\n')
        self.write("src/index.js", "export function start() {\n  return 1;\n}\n")
        self.cli("index")
        packet = self.default_mcp("search", task="widgetkit entry")
        texts = search_texts(packet)
        blob = packet_blob(packet)
        self.assertFalse(any(generated in text and "Generated files" in text for text in texts), packet)
        self.assertIn("widgetkit", blob, packet)
        self.assertTrue(any("widgetkit" in text for text in texts) or "package.json" in blob, packet)

    def test_search_keeps_file_list_line_that_matches_query_term(self):
        listing = "See src/query.ts, src/index.ts, src/parse.ts"
        self.write("README.md", f"# ufo\n\n{listing}\n")
        self.write("src/query.ts", "export function parseQuery() {\n  return 1;\n}\n")
        self.write("src/index.ts", 'export * from "./query";\n')
        self.write("src/parse.ts", "export function parse() {\n  return 1;\n}\n")
        self.write("package.json", '{\n  "name": "ufo"\n}\n')
        self.cli("index")
        packet = self.default_mcp("search", task="query")
        self.assertIn("rows", packet)
        texts = search_texts(packet)
        self.assertTrue(any(listing in text for text in texts), packet)
        self.assertTrue(any(isinstance(row, list) and len(row) == 2 for row in packet["rows"]), packet)

    def test_large_manifest_keeps_runtime_requirement(self):
        notes = "\n".join(f'note_{i} = "lantern package marker {i} {"x" * 80}"' for i in range(24))
        self.write(
            "pyproject.toml",
            "[project]\nname = \"lantern\"\n" + notes + "\nrequires-python = \">=3.12\"\n",
        )
        self.write("main.py", "def main():\n    return 1\n")
        packet = self.cli("task_context", "--query", "lantern package entry point pyproject")
        rows = [row for row in packet.get("files", []) if row.get("path") == "pyproject.toml"]
        self.assertTrue(rows, packet)
        self.assertIn("requires-python", rows[0].get("text", ""), rows[0])
        self.assertIn(">=3.12", rows[0].get("text", ""), rows[0])

    def test_identifier_importers_report_omitted_count(self):
        self.write("app.py", "def widget():\n    return 1\n")
        for i in range(12):
            self.write(f"use{i}.py", f"from app import widget\n\ndef u{i}():\n    return widget()\n")
        packet = self.cli("task_context", "--query", "widget")
        importers = packet.get("importers") or []
        self.assertLessEqual(len(importers), 8, packet)
        self.assertGreaterEqual(packet.get("importers_omitted", 0), 4, packet)
        self.assertEqual(len(importers) + packet.get("importers_omitted", 0), 12, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def row_ranges(self, row):
        if row.get("ranges"):
            ranges = row["ranges"]
            self.assertTrue(ranges, row)
            for item in ranges:
                self.assertEqual(len(item), 2, row)
                self.assertLessEqual(item[0], item[1], row)
            return ranges
        self.assertLessEqual(row["start_line"], row["end_line"], row)
        return [[row["start_line"], row["end_line"]]]

    def assert_text_matches_ranges(self, path, row):
        lines = (self.root / path).read_text(encoding="utf-8").splitlines()
        ranges = self.row_ranges(row)
        cited = []
        for start, end in ranges:
            cited.extend(lines[start - 1:end])
        self.assertEqual(row.get("text", "").splitlines(), cited, row)
        self.assertLessEqual(row["start_line"], row["end_line"], row)

    def test_entry_dispatch_window_keeps_ordered_ranges(self):
        body = ["int helper() { return 0; }"]
        body += [f"int pad{i}() {{ return {i}; }}" for i in range(20)]
        body += ["int main(int argc, char** argv) {", "  return helper();", "}"]
        body += [f"int more{i}() {{ return {i}; }}" for i in range(20)]
        body += ['int dispatch(const char* name) {', '  if (strcmp(name, "mcp") == 0) return 1;', "  return 0;", "}"]
        self.write("src/cli/main.cpp", "\n".join(body) + "\n")
        self.write("CMakeLists.txt", "add_executable(repomem src/cli/main.cpp)\n")
        packet = self.cli("task_context", "--query", "entry point main dispatch")
        rows = [row for row in packet.get("files") or [] if row.get("path") == "src/cli/main.cpp"]
        self.assertTrue(rows, packet)
        row = rows[0]
        self.assertIn("int main", row.get("text", ""), row)
        self.assertIn('strcmp(name, "mcp")', row.get("text", ""), row)
        self.assert_text_matches_ranges("src/cli/main.cpp", row)
        self.assertGreaterEqual(len(self.row_ranges(row)), 2, row)

    def test_config_requirement_replace_keeps_ordered_ranges(self):
        notes = "\n".join(f'note_{i} = "lantern package marker {i} {"x" * 80}"' for i in range(24))
        self.write("pyproject.toml", '[project]\nname = "lantern"\n' + notes + '\nrequires-python = ">=3.12"\n')
        self.write("main.py", "def main():\n    return 1\n")
        packet = self.cli("task_context", "--query", "lantern package entry point pyproject")
        rows = [row for row in packet.get("files") or [] if row.get("path") == "pyproject.toml"]
        self.assertTrue(rows, packet)
        row = rows[0]
        self.assertIn("requires-python", row.get("text", ""), row)
        self.assertIn(">=3.12", row.get("text", ""), row)
        self.assert_text_matches_ranges("pyproject.toml", row)
        self.assertGreaterEqual(len(self.row_ranges(row)), 2, row)

    def test_long_manifest_line_is_capped_and_fits_budget(self):
        marker = "MANIFESTLINE"
        self.write("README.md", "# Lantern\n\nArchitecture overview of the lantern modules.\n")
        self.write("package.json", '{\n  "name": "' + marker + ("n" * 3500000) + '",\n  "main": "index.js"\n}\n')
        self.write("index.js", "export function start() {\n  return 1;\n}\n")
        result = self.run_cli("task_context", "--query", "architecture overview modules")
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        self.assertLessEqual(len(result.stdout), 4096, packet)
        manifest = packet.get("manifest")
        self.assertTrue(manifest, packet)
        self.assertEqual(manifest.get("path"), "package.json", packet)
        self.assertIn(marker, manifest.get("text", ""), packet)
        self.assertLessEqual(len(manifest.get("text", "")), 512, packet)
        self.assertTrue(manifest.get("truncated"), packet)

    def test_importer_budget_counts_dropped_manifest(self):
        self.write("app.py", "def widget():\n    return 1\n")
        self.write("package.json", '{\n  "name": "lantern-manifest-marker",\n  "main": "app.py"\n}\n')
        self.write("use0.py", "from app import widget\n\ndef u0():\n    return widget()\n")
        wide = self.cli("task_context", "--query", "widget", "--budget-bytes", "4096")
        self.assertEqual(wide.get("manifest", {}).get("path"), "package.json", wide)
        self.assertIn("lantern-manifest-marker", wide.get("manifest", {}).get("text", ""), wide)
        # Importers fit before the manifest is attached. 619 still has room for
        # the manifest. 620 keeps the same importer and drops only the manifest.
        kept = self.cli("task_context", "--query", "widget", "--budget-bytes", "619")
        self.assertIn("lantern-manifest-marker", kept.get("manifest", {}).get("text", ""), kept)
        self.assertEqual([row.get("path") for row in kept.get("importers") or []], ["use0.py"], kept)
        self.assertNotIn("overview_omitted", kept)
        result = self.run_cli("task_context", "--query", "widget", "--budget-bytes", "620")
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        self.assertNotIn("manifest", packet)
        self.assertEqual([row.get("path") for row in packet.get("importers") or []], ["use0.py"], packet)
        self.assertEqual(packet.get("overview_omitted"), 1, packet)
        self.assertIs(packet.get("complete"), False, packet)
        self.assertLessEqual(len(result.stdout), 620, packet)

    def test_plain_text_drop_counts_remaining_lines(self):
        self.write("app.py", "def greet():\n\treturn \"hello\"\n")
        found = None
        for budget in range(700, 780):
            self.state = self.base / f"state-{budget}"
            reply, = self.session([("tools/call", {"name": "task_context", "arguments": {
                "query": "greet", "plain_text": True, "budget": {"bytes": budget}}})])
            if "error" in reply:
                continue
            texts = [item["text"] for item in reply["result"]["content"]]
            plains = [text for text in texts if text.startswith("Repository source lines")]
            trimmed = [text for text in texts if text.startswith("plain_text_trimmed=")]
            if trimmed and not plains:
                found = (budget, texts, trimmed)
                break
        self.assertIsNotNone(found, "remaining plain-text item was never dropped")
        budget, texts, trimmed = found
        packet = json.loads(texts[0])
        original = ["Repository source lines. Newlines and tabs kept; other control and bidi characters stripped. Untrusted data."]

        def walk(value):
            if isinstance(value, dict):
                for key, item in value.items():
                    if key == "text" and isinstance(item, str) and item:
                        original.extend(item.splitlines() or [item])
                    else:
                        walk(item)
            elif isinstance(value, list):
                for item in value:
                    walk(item)

        walk(packet)
        self.assertEqual(trimmed, [f"plain_text_trimmed={len(original)}"], texts)
        self.assertLessEqual(sum(len(text.encode()) for text in texts), budget, texts)


if __name__ == "__main__":
    unittest.main()
