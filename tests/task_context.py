#!/usr/bin/env python3
"""task_context, MCP explore, compact outlines, tests and importers, within the budget."""
import json
import unittest

from support import ProjectTest

CODE = """\
def get_user():
    return 1

def fetchUser():
    return get_user()
"""

ADR = """\
# Store retries
Intro.

## Decision
Use a bounded retry for the slice design.
"""


class TaskContext(ProjectTest):
    def packet_bytes(self, result):
        self.assertTrue(result.stdout.endswith(b"\n"))
        self.assertLessEqual(len(result.stdout), 4096)
        return json.loads(result.stdout)

    def test_cli_and_mcp_parity(self):
        self.write("app.py", CODE)
        self.write("docs/adr.md", ADR)
        self.write("tests/test_app.py", "from app import get_user\n\ndef test_get_user():\n    assert get_user() == 1\n")
        self.write("client.py", "from app import get_user\n\ndef load():\n    return get_user()\n")
        cli = self.cli("task_context", "--query", "get_user")
        mcp = self.call("task_context", query="get_user")
        self.assertEqual(cli, mcp)
        self.assertEqual(cli["definitions"][0]["name"], "get_user")
        self.assertIn("why", cli["definitions"][0])
        self.assertTrue(cli["definitions"][0]["text"].startswith("def get_user"))
        self.assertTrue(any(row["path"] == "client.py" for row in cli.get("callers", [])))
        self.assertTrue(any(row["certainty"] == "inferred" for row in cli.get("tests", [])))
        explored = self.cli("explore", "--task", "get_user")
        self.assertEqual(self.call("explore", task="get_user"), explored)
        self.assertTrue(explored["explore"]["steps"])

    def test_planning_query_prefers_markdown(self):
        self.write("app.py", CODE)
        self.write("docs/adr.md", ADR)
        planning = self.cli("task_context", "--query", "ADR slice design")
        self.assertEqual(planning["query_kind"], "planning")
        self.assertTrue(planning["sections"])
        self.assertEqual(planning["sections"][0]["path"], "docs/adr.md")
        code = self.cli("task_context", "--query", "get_user")
        self.assertEqual(code["query_kind"], "code")
        self.assertEqual(code["definitions"][0]["name"], "get_user")
        self.assertEqual(self.call("task_context", query="ADR slice design")["sections"][0]["path"], "docs/adr.md")

    def test_budget_omitted_and_next_handles(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        full = self.run_cli("task_context", "--query", "item")
        packet = self.packet_bytes(full)
        self.assertTrue(packet["definitions"])
        small = self.run_cli("task_context", "--query", "item", "--budget-bytes", "700")
        if small.returncode:
            self.assertEqual(json.loads(small.stderr)["error"], "budget_too_small")
        else:
            cut = self.packet_bytes(small)
            self.assertLessEqual(len(small.stdout), 700)
            self.assertTrue(cut.get("definitions_omitted") or cut.get("next"))
            if cut.get("next"):
                self.assertTrue(all(len(handle) == 32 for handle in cut["next"]))
        tiny = self.run_cli("task_context", "--query", "item", "--budget-bytes", "40")
        self.assertEqual(tiny.returncode, 1)
        self.assertEqual(json.loads(tiny.stderr)["error"], "budget_too_small")

    def test_secret_file_is_excluded(self):
        self.write("app.py", CODE)
        secret, name = "q7Lr" + "9TzK2mWx" * 4, "api" + "_key"
        self.write("hidden.py", f"def get_user_secret():\n    {name} = '{secret}'\n")
        result = self.run_cli("task_context", "--query", "get_user_secret")
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        blob = result.stdout + result.stderr
        self.assertNotIn(secret.encode(), blob)
        self.assertNotIn(b"get_user_secret", blob)
        self.assertNotIn(b"hidden.py", blob)
        self.assertFalse(any(row.get("name") == "get_user_secret" for row in packet.get("definitions", [])))
        self.cli("slice", "--path", "hidden.py", error="blocked_path")

    def test_code_outline_and_includes(self):
        self.write("app.py", CODE)
        self.write("client.py", "from app import get_user\n\ndef load():\n    return get_user()\n")
        self.write("tests/test_app.py", "from app import get_user\n\ndef test_get_user():\n    return get_user()\n")
        outline = self.cli("slice", "--path", "app.py")
        self.assertEqual([(row["name"], row["kind"], row["start_line"], row["end_line"]) for row in outline["symbols"]],
                         [("get_user", "function", 1, 2), ("fetchUser", "function", 4, 5)])
        self.assertNotIn("definitions", outline)
        self.assertNotIn("signature", outline["symbols"][0])
        self.assertEqual(self.call("read_symbol", path="app.py"), outline)
        sliced = self.cli("slice", "--symbol", "get_user", "--include", "tests", "--include", "importers")
        self.assertTrue(sliced["tests"])
        self.assertTrue(all(row["certainty"] == "inferred" for row in sliced["tests"]))
        self.assertTrue(any(row["path"] == "client.py" for row in sliced["importers"]))
        self.assertTrue(all(row["certainty"] in ("certain", "inferred") for row in sliced["importers"]))
        self.assertEqual(self.call("read_symbol", symbol="get_user", include=["tests", "importers"]), sliced)
        impact = self.cli("impact", "--symbol", "get_user", "--include", "tests", "--include", "importers")
        self.assertTrue(impact["tests"])
        self.assertTrue(impact["importers"])
        self.assertEqual(self.call("impact", symbol="get_user", include=["tests", "importers"]), impact)
        markdown = self.cli("slice", "--path", "docs/adr.md") if (self.root / "docs/adr.md").exists() else None
        self.write("docs/adr.md", ADR)
        headings = self.cli("slice", "--path", "docs/adr.md")
        self.assertEqual(headings["kind"], "document")
        self.assertIn("headings", headings)

    def test_zero_match_query_returns_no_hits(self):
        self.write("app.py", CODE)
        self.write("docs/adr.md", ADR)
        packet = self.cli("task_context", "--query", "zzqx_absent_token")
        self.assertEqual(packet["definitions"], [])
        self.assertEqual(packet["sections"], [])
        self.assertNotIn("definitions_omitted", packet)
        self.assertNotIn("sections_omitted", packet)
        self.assertEqual(self.call("task_context", query="zzqx_absent_token")["definitions"], [])

    def test_importer_path_boundary_and_certainty(self):
        self.write("app.py", CODE)
        self.write("myapp.py", "def other():\n    return 0\n")
        self.write("client.py", "from app import get_user\n")
        self.write("path_user.js", "import app from './app.py';\n")
        self.write("user.py", "from myapp import other\n")
        self.write("user.js", "import other from './myapp.py';\n")
        sliced = self.cli("slice", "--symbol", "get_user", "--path", "app.py", "--include", "importers")
        by_path = {row["path"]: row for row in sliced["importers"]}
        self.assertNotIn("user.py", by_path)
        self.assertNotIn("user.js", by_path)
        self.assertEqual(by_path["client.py"]["certainty"], "inferred")
        self.assertEqual(by_path["path_user.js"]["certainty"], "certain")
        self.assertEqual(self.call("read_symbol", symbol="get_user", path="app.py", include=["importers"]), sliced)

    def test_true_omitted_counts_before_caps(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(40))
        self.write("many.py", body)
        packet = self.cli("task_context", "--query", "item", "--budget-bytes", "16384")
        self.assertEqual(len(packet["definitions"]), 40)
        self.assertNotIn("definitions_omitted", packet)
        self.assertIs(packet.get("complete"), True)
        tight = self.run_cli("task_context", "--query", "item", "--budget-bytes", "4096")
        self.assertEqual(tight.returncode, 0, tight.stderr)
        cut = json.loads(tight.stdout)
        self.assertTrue(cut.get("definitions_omitted") or cut.get("more"))
        self.assertIs(cut.get("complete"), False)
        self.assertLessEqual(len(tight.stdout), 4096)
        headings = "".join(f"# Head {i:02d}\nshared heading text\n\n" for i in range(40))
        self.write("docs/heads.md", headings)
        sections = self.cli("task_context", "--query", "Head", "--budget-bytes", "16384")
        self.assertEqual(len(sections["sections"]), 40)
        self.assertNotIn("sections_omitted", sections)

    def test_mixed_query_ranks_readme_and_architecture_first(self):
        self.write("README.md", "# Demo\n\nCrates: meldi-core, meldi-shell, meldi-store.\nSee docs/ and spikes/.\n")
        self.write("docs/guide.md", "# Guide\nArchitecture notes.\n")
        self.write("spikes/s1/src/main.rs", "fn main() {\n    helper();\n}\n")
        self.write("app/meldi-core/src/lib.rs", "pub fn helper() {}\n")
        self.write("src/core/engine.cpp", "void architecture_index() {}\n")
        packet = self.cli("task_context", "--query", "main subsystems crates architecture")
        self.assertEqual(packet["query_kind"], "orientation")
        blob = json.dumps(packet)
        self.assertIn("meldi-core", blob)
        self.assertIn("meldi-shell", blob)
        self.assertIn("docs/", blob)
        self.assertIn("meldi-core", packet.get("modules", []))
        self.assertNotIn("human-reviewed", packet.get("modules", []))
        if packet.get("definitions_omitted") or packet.get("sections_omitted") or packet.get("more"):
            self.assertIs(packet.get("complete"), False)
        self.assertTrue(packet.get("architecture", {}).get("subsystems"))
        self.assertEqual(packet.get("readme", {}).get("path"), "README.md")
        self.assertTrue(packet.get("modules"))
        if packet.get("sections"):
            self.assertEqual(packet["sections"][0]["path"], "README.md")

    def test_entrypoint_query_includes_config_and_entry_files(self):
        self.write("CMakeLists.txt", "add_executable(repomem src/cli/main.cpp)\n")
        self.write("src/cli/main.cpp", "int main() {\n    if (op->name == \"mcp\") return 0;\n    return 1;\n}\n")
        self.write("package.json", "{\n  \"name\": \"ufo\"\n}\n")
        self.write("src/index.ts", "export * from \"./parse\";\n")
        self.write("boot/limine.conf", "timeout: 0\nserial: yes\neditor_enabled: no\n")
        self.write("tests/__init__.py", "VALUE = 1\n")
        packet = self.cli("task_context", "--query", "CMakeLists mcp.json entry point")
        self.assertEqual(packet["query_kind"], "entrypoint")
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertIn("CMakeLists.txt", paths)
        self.assertIn("src/cli/main.cpp", paths)
        self.assertIn("boot/limine.conf", paths)
        self.assertNotIn("tests/__init__.py", paths)
        blob = json.dumps(packet)
        self.assertIn("add_executable(repomem", blob)
        self.assertIn("src/cli/main.cpp", blob)
        self.assertIn("serial: yes", blob)
        self.assertIn("op->name == \\\"mcp\\\"", blob)

    def test_entrypoint_ranks_query_files_and_handler_lines(self):
        self.write("CMakeLists.txt", "add_executable(repomem src/cli/main.cpp)\n")
        self.write(
            "src/cli/main.cpp",
            "int cli() {\n"
            "    auto folder = home / \".local/share/branchlore\";\n"
            + "".join(f"    int pad_{i} = {i};\n" for i in range(16))
            + "    if (op->name == \"setup\") return 1;\n"
            "    if (op->name == \"mcp\") return serve();\n"
            "    return 0;\n"
            "}\n",
        )
        self.write("app/meldi-core/Cargo.toml", "[package]\nname = \"meldi-core\"\n")
        self.write("app/meldi-store/Cargo.toml", "[package]\nname = \"meldi-store\"\n")
        self.write("app/meldi-ui/Cargo.toml", "[package]\nname = \"meldi-ui\"\n")
        self.write("app/meldi-shell/Cargo.toml", "[package]\nname = \"meldi-shell\"\n")
        self.write("app/Cargo.toml", "[workspace]\nmembers = [\"meldi-shell\"]\n")
        self.write(
            "app/meldi-shell/src/main.rs",
            "fn main() {\n    run_shell();\n}\n"
            + "".join(f"fn pad_{i}() {{}}\n" for i in range(16))
            + "fn fail_startup() {\n    let _ = \"meldi_core\";\n}\n",
        )
        self.write("spikes/s1-laya/src/main.rs", "fn main() {\n    spike();\n}\n")
        self.write("rust-toolchain.toml", "[toolchain]\nchannel = \"1.100.1\"\n")
        handler = self.cli("task_context", "--query", "CMakeLists mcp.json install-branchlore entry point")
        main_rows = [row for row in handler.get("files", []) if row["path"] == "src/cli/main.cpp"]
        self.assertTrue(main_rows)
        self.assertIn("op->name == \"mcp\"", main_rows[0]["text"])
        ranked = self.cli("task_context", "--query", "meldi-shell main rust-toolchain entry point")
        paths = [row["path"] for row in ranked.get("files", [])]
        self.assertIn("rust-toolchain.toml", paths)
        self.assertIn("app/meldi-shell/src/main.rs", paths)
        self.assertIn("app/meldi-shell/Cargo.toml", paths)
        self.assertIn("app/Cargo.toml", paths)
        self.assertLess(paths.index("rust-toolchain.toml"), paths.index("spikes/s1-laya/src/main.rs"))
        self.assertLess(paths.index("app/meldi-shell/src/main.rs"), paths.index("spikes/s1-laya/src/main.rs"))
        self.assertLess(paths.index("app/meldi-shell/Cargo.toml"), paths.index("app/meldi-core/Cargo.toml"))
        shell = [row for row in ranked.get("files", []) if row["path"] == "app/meldi-shell/src/main.rs"]
        self.assertTrue(shell)
        self.assertIn("fn main()", shell[0]["text"])
        self.assertNotIn("fail_startup", shell[0]["text"])

    def test_more_continues_omitted_items(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        first = self.cli("task_context", "--query", "item", "--budget-bytes", "900")
        self.assertTrue(first.get("more") or first.get("definitions_omitted"))
        if not first.get("more"):
            self.skipTest("packet kept every hit")
        self.assertEqual(len(first["more"].split(":")[0]), 64)
        self.assertEqual(first["more"].count(":"), 2)
        self.assertIs(first.get("complete"), False)
        second = self.cli("task_context", "--query", "item", "--more", first["more"], "--budget-bytes", "900")
        first_names = {row["name"] for row in first.get("definitions", [])}
        second_names = {row["name"] for row in second.get("definitions", [])}
        self.assertTrue(second_names)
        self.assertTrue(first_names.isdisjoint(second_names) or second.get("more") != first.get("more"))

    def test_tight_budget_keeps_first_hit(self):
        text = "def wide():\n    return '" + ("x" * 1200) + "'\n"
        self.write("wide.py", text)
        full = self.run_cli("task_context", "--query", "wide")
        packet = self.packet_bytes(full)
        self.assertEqual(packet["definitions"][0]["name"], "wide")
        tight = len(full.stdout) + 16
        result = self.run_cli("task_context", "--query", "wide", "--budget-bytes", str(tight))
        self.assertEqual(result.returncode, 0, result.stderr)
        kept = json.loads(result.stdout)
        self.assertEqual(kept["definitions"][0]["name"], "wide")
        self.assertLessEqual(len(result.stdout), tight)

    def page_rows(self, query, budget):
        seen = {"files": [], "definitions": [], "sections": []}
        more = None
        pages = 0
        last = None
        while pages < 20:
            args = ["task_context", "--query", query, "--budget-bytes", str(budget)]
            if more:
                args.extend(["--more", more])
            packet = self.cli(*args)
            pages += 1
            last = packet
            for key, label in (("files", "path"), ("definitions", "name"), ("sections", "heading")):
                for row in packet.get(key, []):
                    token = (row.get("path"), row.get(label), row.get("start_line"))
                    self.assertNotIn(token, seen[key], packet)
                    seen[key].append(token)
            nxt = packet.get("more")
            if not nxt:
                break
            self.assertNotEqual(nxt, more)
            more = nxt
        self.assertIsNotNone(last)
        self.assertIs(last.get("complete"), True)
        self.assertNotIn("more", last)
        return seen, pages

    def test_more_pages_do_not_repeat_or_lose_rows(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        seen, pages = self.page_rows("item", 900)
        self.assertGreater(pages, 1)
        self.assertEqual(len(seen["definitions"]), 24)

    def test_more_pages_cover_files_definitions_and_sections(self):
        self.write("README.md", "# Demo\n\nArchitecture overview.\n\n" + "".join(
            f"## Part {i}\n\nArchitecture overview {i}.\n\n" for i in range(12)))
        self.write("src/engine.cpp", "".join(
            f"void helper_{i}() {{\n    architecture_index();\n}}\n" for i in range(12)))
        self.write("CMakeLists.txt", "add_executable(demo src/engine.cpp)\n")
        self.write("src/main.cpp", "int main() { return 0; }\n")
        full = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "16384")
        seen, pages = self.page_rows("architecture overview", 900)
        self.assertGreater(pages, 1)
        self.assertEqual(len(seen["definitions"]), len(full.get("definitions", [])))
        self.assertEqual(len(seen["sections"]), len(full.get("sections", [])))
        first = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "900")
        self.assertIn("more", first)
        offsets = first["more"].rsplit(":", 1)[-1]
        kept = len(first.get("files", [])) + len(first.get("definitions", [])) + len(first.get("sections", []))
        if kept == 0:
            self.assertEqual(offsets, "0.0.0")
            self.assertTrue(first.get("architecture") or first.get("readme") or first.get("modules"))
        second = self.cli("task_context", "--query", "architecture overview", "--more", first["more"],
                          "--budget-bytes", "900")
        self.assertNotEqual(second.get("more"), first.get("more"))
        self.assertTrue(second.get("definitions") or second.get("sections") or second.get("files"))
        for i in range(8):
            self.write(f"pkg{i}/package.json", "{\n  \"name\": \"demo-%d\",\n  \"main\": \"index.js\"\n}\n" % i)
            self.write(f"pkg{i}/index.js", "export function main() { return %d; }\n" % i)
        entry_full = self.cli("task_context", "--query", "CMakeLists entry point", "--budget-bytes", "16384")
        entry_seen, entry_pages = self.page_rows("CMakeLists entry point", 900)
        self.assertGreater(entry_pages, 1)
        self.assertEqual(len(entry_seen["files"]), len(entry_full.get("files", [])))
        self.assertEqual(entry_seen["definitions"], [])
        self.assertEqual(entry_seen["sections"], [])

    def test_more_handle_errors_and_query_binding(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        first = self.cli("task_context", "--query", "item", "--budget-bytes", "900")
        self.assertIn("more", first)
        handle = first["more"]
        self.assertEqual(len(handle.split(":")[0]), 64)
        self.cli("task_context", "--query", "item", "--more", "not-a-handle", error="invalid_arguments")
        self.cli("task_context", "--query", "other", "--more", handle, error="invalid_arguments")
        stale = ("0" * 64) + handle[64:]
        self.cli("task_context", "--query", "item", "--more", stale, error="stale_handle")
        past = handle.rsplit(".", 1)[0] + ".9999"
        self.cli("task_context", "--query", "item", "--more", past, error="invalid_arguments")

    def test_entry_count_is_not_an_entrypoint_query(self):
        self.write("app.py", "def entry_count():\n    return 1\n")
        packet = self.cli("task_context", "--query", "entry_count")
        self.assertEqual(packet["query_kind"], "code")
        self.assertEqual(packet["definitions"][0]["name"], "entry_count")

    def test_root_readme_beats_nested_readme(self):
        self.write("README.md", "# Root\n\nRoot architecture notes.\n")
        self.write("docs/README.md", "# Nested\n\nNested notes.\n")
        packet = self.cli("task_context", "--query", "architecture notes")
        self.assertEqual(packet.get("readme", {}).get("path"), "README.md")

    def test_mixed_keeps_body_only_matches_lower(self):
        self.write("README.md", "# Demo\n\nArchitecture overview.\n")
        self.write("src/engine.cpp", "void helper() {\n    architecture_index();\n}\n")
        packet = self.cli("task_context", "--query", "architecture overview")
        names = [row["name"] for row in packet.get("definitions", [])]
        self.assertIn("helper", names)

    def test_mixed_query_drops_unmatched_definitions(self):
        self.write("README.md", "# Demo\n\nArchitecture overview.\n")
        self.write("src/engine.cpp", "void helper() {\n    architecture_index();\n}\nvoid unrelated() {\n    return;\n}\n")
        packet = self.cli("task_context", "--query", "architecture overview")
        names = [row["name"] for row in packet.get("definitions", [])]
        self.assertIn("helper", names)
        self.assertNotIn("unrelated", names)

    def test_planning_query_with_entry_words_stays_planning(self):
        self.write("docs/adr.md", ADR)
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        packet = self.cli("task_context", "--query", "ADR entry point design")
        self.assertEqual(packet["query_kind"], "planning")
        self.assertNotIn("files", packet)

    def test_entrypoint_budget_returns_and_keeps_entry_files(self):
        self.write("README.md", "# Demo\n\nSee src/engine.cpp and tests/test_app.py.\n")
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        self.write("src/main.cpp", "int main() { return 0; }\n")
        self.write("src/engine.cpp", "void helper() {}\n")
        packet = self.cli("task_context", "--query", "CMakeLists entry point", "--budget-bytes", "900")
        self.assertEqual(packet["query_kind"], "entrypoint")
        self.assertTrue(any(row["path"] == "CMakeLists.txt" for row in packet.get("files", [])))
        self.assertNotIn("readme", packet)
        self.assertEqual(packet.get("sections"), [])
        self.assertEqual(packet.get("definitions"), [])
        self.assertEqual(packet.get("callers"), [])
        self.assertEqual(packet.get("tests"), [])

    def test_entrypoint_compact_search_cites_few_files(self):
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        self.write("src/main.cpp", "int main() { return 0; }\n")
        for i in range(8):
            self.write(f"src/extra_{i}.cpp", f"void extra_{i}() {{ /* entry point cmake main */ }}\n")
        packet = self.cli("context", "--task", "CMakeLists entry point", "--compact")
        paths = []
        for row in packet["lines"]:
            if row[0] not in paths:
                paths.append(row[0])
        self.assertLessEqual(len(paths), 6)

    def test_mcp_plain_source_lines_keep_quotes(self):
        self.write("app.py", "def greet():\n    return \"hello\"\n")
        reply = self.call("task_context", query="greet")
        self.assertEqual(reply["definitions"][0]["name"], "greet")
        reply, = self.session([("tools/call", {"name": "task_context", "arguments": {"query": "greet"}})])
        plain = "\n".join(item["text"] for item in reply["result"]["content"][1:])
        self.assertIn('return "hello"', plain)


if __name__ == "__main__":
    unittest.main()
