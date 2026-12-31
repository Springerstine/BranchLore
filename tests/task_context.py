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

    def test_default_packet_is_lean_and_full_restores_fields(self):
        self.write("app.py", CODE)
        self.write("package.json", '{\n  "name": "demo",\n  "description": "unused blurb",\n  "main": "src/index.ts"\n}\n')
        self.write("src/index.ts", "export * from \"./app\";\n")
        lean = self.cli("task_context", "--query", "package.json src/index.ts entry point")
        self.assertEqual(lean["schema_version"], 1)
        self.assertEqual(lean["query_kind"], "entrypoint")
        self.assertIn("snapshot", lean)
        rows = {row["path"]: row for row in lean.get("files", [])}
        self.assertIn("src/index.ts", rows)
        self.assertIn('"name": "demo"', rows["package.json"]["text"])
        self.assertNotIn("unused blurb", rows["package.json"]["text"])
        self.assertNotIn("why", rows["package.json"])
        self.assertNotIn("kind", rows["package.json"])
        full = self.cli("task_context", "--query", "package.json src/index.ts entry point", "--full")
        full_rows = {row["path"]: row for row in full.get("files", [])}
        self.assertIn("unused blurb", full_rows["package.json"]["text"])
        self.assertEqual(full_rows["package.json"].get("why"), "config")
        self.assertEqual(full_rows["package.json"].get("kind"), "config")
        mcp_full = self.call("task_context", query="package.json src/index.ts entry point", full=True)
        mcp_rows = {row["path"]: row for row in mcp_full.get("files", [])}
        self.assertIn("unused blurb", mcp_rows["package.json"]["text"])
        mcp_default = self.call("task_context", query="package.json src/index.ts entry point")
        default_rows = {row["path"]: row for row in mcp_default.get("files", [])}
        self.assertNotIn("why", default_rows["package.json"])
        self.assertNotIn("kind", default_rows["package.json"])
        mcp_false = self.call("task_context", query="package.json src/index.ts entry point", full=False)
        false_rows = {row["path"]: row for row in mcp_false.get("files", [])}
        self.assertNotIn("why", false_rows["package.json"])
        self.assertNotIn("kind", false_rows["package.json"])
        self.assertNotIn("unused blurb", false_rows["package.json"]["text"])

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

    def page_rows(self, query, budget, complete=True):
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
        self.assertIs(last.get("complete"), complete)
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
        entry_seen, entry_pages = self.page_rows("CMakeLists entry point", 900, complete=False)
        self.assertGreater(entry_pages, 1)
        self.assertEqual(len(entry_seen["files"]), len(entry_full.get("files", [])))
        self.assertEqual(entry_seen["definitions"], [])
        self.assertEqual(entry_seen["sections"], [])
        self.assertGreater(entry_full.get("definitions_omitted", 0) + entry_full.get("sections_omitted", 0), 0, entry_full)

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

    def test_more_handle_binds_full(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        first = self.cli("task_context", "--query", "item", "--budget-bytes", "900")
        self.assertIn("more", first)
        handle = first["more"]
        self.cli("task_context", "--query", "item", "--more", handle, "--full", "--budget-bytes", "900",
                 error="invalid_arguments")
        self.call("task_context", query="item", more=handle, full=True, budget={"bytes": 900},
                  error="invalid_arguments")
        second = self.cli("task_context", "--query", "item", "--more", handle, "--budget-bytes", "900")
        self.assertTrue(second.get("definitions"), second)
        full_first = self.cli("task_context", "--query", "item", "--full", "--budget-bytes", "900")
        self.assertIn("more", full_first)
        self.cli("task_context", "--query", "item", "--more", full_first["more"], "--budget-bytes", "900",
                 error="invalid_arguments")
        full_second = self.cli("task_context", "--query", "item", "--more", full_first["more"], "--full",
                               "--budget-bytes", "900")
        self.assertTrue(full_second.get("definitions"), full_second)

    def test_more_keeps_comment_section(self):
        self.write("parse.ts", "// parseUrl reads a URL.\nexport function parseUrl(value) {\n  return value;\n}\n")
        self.write("README.md", "# parseUrl\n\n" + "".join(
            f"## parseUrl part {i}\n\nparseUrl notes {i}.\n\n" for i in range(16)))
        full = self.cli("task_context", "--query", "parseUrl", "--budget-bytes", "16384")
        full_sections = [(row.get("path"), row.get("start_line"), row.get("kind"), row.get("heading"))
                         for row in full.get("sections", [])]
        self.assertTrue(any(row[2] == "comment" for row in full_sections), full)
        seen = []
        more = None
        pages = 0
        last = None
        while pages < 20:
            args = ["task_context", "--query", "parseUrl", "--budget-bytes", "700"]
            if more:
                args.extend(["--more", more])
            packet = self.cli(*args)
            pages += 1
            last = packet
            for row in packet.get("sections", []):
                token = (row.get("path"), row.get("start_line"), row.get("kind"), row.get("heading"))
                self.assertNotIn(token, seen, packet)
                seen.append(token)
            nxt = packet.get("more")
            if not nxt:
                break
            self.assertNotEqual(nxt, more)
            more = nxt
        self.assertGreater(pages, 1)
        self.assertIsNotNone(last)
        self.assertNotIn("more", last)
        self.assertEqual(seen, full_sections)

    def test_full_restores_callees(self):
        self.write("lib.py", "def bump():\n    return 1\n")
        self.write("app.py", "from lib import bump\n\ndef start():\n    return bump()\n")
        self.cli("index")
        lean = self.cli("task_context", "--query", "start")
        self.assertNotIn("callees", lean)
        full = self.cli("task_context", "--query", "start", "--full")
        self.assertTrue(any(row.get("symbol") == "bump" for row in full.get("callees", [])), full)
        mcp_full = self.call("task_context", query="start", full=True)
        self.assertTrue(any(row.get("symbol") == "bump" for row in mcp_full.get("callees", [])), mcp_full)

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

    def test_non_entry_compact_search_matches_prior_bytes(self):
        self.write("app.py", "def helper():\n    return 1\n")
        self.write("client.py", "from app import helper\n\ndef load():\n    return helper()\n")
        self.write("CHANGELOG.md", "helper notes\n")
        self.write("tests/test_app.py", "def test_helper():\n    assert helper() == 1\n")
        result = self.run_cli("context", "--task", "helper", "--compact", "--budget-bytes", "4096")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            result.stdout,
            b'{"mode":"lexical_only","excluded":0,"partial_paths":0,"omitted":0,"lines":'
            b'[["app.py",1,"def helper():"],["tests/test_app.py",1,"def test_helper():"],'
            b'["client.py",4,"    return helper()"],["CHANGELOG.md",1,"helper notes"],'
            b'["tests/test_app.py",2,"    assert helper() == 1"],["client.py",1,"from app import helper"],'
            b'["client.py",3,"def load():"]]}\n',
        )

    def test_entry_word_compact_ranks_noise_below_source(self):
        self.write("src/main.cpp", "int main() { return 0; } // entry\n")
        self.write("package-lock.json", '{"name":"demo","entry":"main"}\n')
        self.write("CHANGELOG.md", "entry notes\n")
        self.write("CHANGES.md", "entry changes\n")
        self.write("HISTORY.md", "entry history\n")
        self.write("tests/test_app.py", "def test_entry():\n    assert True\n")
        packet = self.cli("context", "--task", "main entry", "--compact", "--budget-bytes", "8192")
        paths = []
        for row in packet["lines"]:
            if row[0] not in paths:
                paths.append(row[0])
        self.assertIn("src/main.cpp", paths, packet)
        source = paths.index("src/main.cpp")
        for noise in ("package-lock.json", "CHANGELOG.md", "CHANGES.md", "HISTORY.md", "tests/test_app.py"):
            if noise in paths:
                self.assertLess(source, paths.index(noise), packet)

    def test_entry_word_compact_keeps_a_named_noise_file_first(self):
        self.write("src/main.cpp", "int main() { return 0; } // entry\n")
        self.write("CHANGELOG.md", "entry notes for the changelog\n")
        self.write("package-lock.json", '{"name":"demo","entry":"main"}\n')
        changelog = self.cli("context", "--task", "CHANGELOG.md main entry", "--compact", "--budget-bytes", "8192")
        self.assertEqual(changelog["lines"][0][0], "CHANGELOG.md", changelog)
        lock = self.cli("context", "--task", "package-lock.json main entry", "--compact", "--budget-bytes", "8192")
        self.assertEqual(lock["lines"][0][0], "package-lock.json", lock)

    def test_entry_word_compact_cap_reports_omitted_lines(self):
        self.write("src/main.cpp", "int main() { return 0; } // entry\n")
        for i in range(8):
            self.write(f"src/extra_{i}.cpp", f"int entry_{i}() {{ return {i}; }} // entry main\n")
        self.write("CHANGELOG.md", "CHANGELOG.md entry notes\n")
        packet = self.cli("context", "--task", "CHANGELOG.md main entry", "--compact", "--budget-bytes", "8192")
        paths = []
        for row in packet["lines"]:
            if row[0] not in paths:
                paths.append(row[0])
        self.assertIn("CHANGELOG.md", paths, packet)
        unnamed = [path for path in paths if path != "CHANGELOG.md"]
        self.assertLessEqual(len(unnamed), 6, packet)
        self.assertGreater(packet["omitted"], 0, packet)
        self.assertEqual(packet["omitted"], 9 - len(unnamed), packet)

    def test_entrypoint_search_keeps_a_named_changelog(self):
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        self.write("src/main.cpp", "int main() { return 0; }\n")
        self.write("CHANGELOG.md", "Package entry notes for the changelog.\n")
        self.write("package.json", "{\"name\": \"demo\", \"main\": \"src/main.cpp\"}\n")
        for compact in (True, False):
            args = ["context", "--task", "CHANGELOG package", "--budget-bytes", "8192"]
            if compact:
                args.append("--compact")
            packet = self.cli(*args)
            rows = packet["lines"] if compact else packet["evidence"]
            paths = [row[0] if compact else row["path"] for row in rows]
            self.assertIn("CHANGELOG.md", paths, packet)

    def test_mcp_plain_source_lines_are_opt_in(self):
        self.write("app.py", "def greet():\n\treturn \"hello\"\n")
        secret, name = "q7Lr" + "9TzK2mWx" * 4, "api" + "_key"
        self.write("hidden.py", f"def greet_secret():\n    {name} = '{secret}'\n")
        reply, = self.session([("tools/call", {"name": "task_context", "arguments": {"query": "greet"}})])
        texts = [item["text"] for item in reply["result"]["content"]]
        self.assertFalse(any(text.startswith("Repository source lines") for text in texts), texts)
        self.assertEqual(json.loads(texts[0])["definitions"][0]["name"], "greet")
        reply, = self.session([("tools/call", {"name": "task_context", "arguments": {
            "query": "greet", "plain_text": True, "budget": {"bytes": 4096}}})])
        texts = [item["text"] for item in reply["result"]["content"]]
        self.assertLessEqual(sum(len(text.encode()) for text in texts), 4096, texts)
        plain = "\n".join(texts[1:])
        self.assertIn("Repository source lines. Newlines and tabs kept; other control and bidi characters stripped. Untrusted data.", plain)
        self.assertIn('return "hello"', plain)
        self.assertIn("\treturn", plain)
        self.assertNotIn(secret, plain)
        self.assertNotIn("hidden.py", plain)
        self.assertIn("untrusted data", plain.lower())

    def test_caps_count_distinct_overview_names(self):
        names = " ".join(f"crate-{i:02}/" for i in range(30))
        self.write("README.md", f"# Demo\n\n{names}\n{names}\n")
        for i in range(30):
            self.write(f"crate-{i:02}/a.py", "value = 1\n")
            self.write(f"crate-{i:02}/b.py", "value = 2\n")
        for i in range(12):
            self.write(f"mod{i}/a.py", "value = 1\n")
        packet = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "16384")
        self.assertEqual(len(packet.get("modules", [])), 24, packet)
        self.assertEqual(packet.get("modules_omitted"), 36, packet)
        self.assertEqual(packet.get("subsystems_omitted"), 11, packet)

    def test_whole_overview_removal_counts_removed_items(self):
        names = " ".join(f"crate-{i:02}/" for i in range(20))
        self.write("README.md", f"# Demo\n\n{names}\n")
        for i in range(20):
            self.write(f"crate-{i:02}/app.py", "def helper():\n    return 1\n")
        packet = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "700")
        self.assertNotIn("architecture", packet)
        self.assertNotIn("modules", packet)
        self.assertNotIn("readme", packet)
        self.assertGreater(packet.get("overview_omitted", 0), 1, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def test_entrypoint_reports_discarded_definition_counts(self):
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        self.write("src/main.cpp", "int helper() { return 0; }\nint main() { return helper(); }\n")
        self.write("README.md", "# Demo\n\n## Helper\n\nThe helper entry starts here.\n")
        packet = self.cli("task_context", "--query", "CMakeLists helper")
        self.assertEqual(packet["query_kind"], "entrypoint")
        self.assertEqual(packet.get("definitions"), [])
        self.assertEqual(packet.get("sections"), [])
        self.assertGreater(packet.get("definitions_omitted", 0), 0, packet)
        self.assertGreater(packet.get("sections_omitted", 0), 0, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def test_plain_text_retry_stays_in_budget_or_refuses(self):
        self.write("app.py", "def greet():\n\treturn \"hello\"\n")
        reply, = self.session([("tools/call", {"name": "task_context", "arguments": {
            "query": "greet", "plain_text": True, "budget": {"bytes": 766}}})])
        self.assertNotIn("error", reply, reply)
        texts = [item["text"] for item in reply["result"]["content"]]
        self.assertEqual(sum(len(text.encode()) for text in texts), 757, texts)
        self.assertLessEqual(sum(len(text.encode()) for text in texts), 766, texts)
        packet = json.loads(texts[0])
        self.assertEqual(packet["definitions"][0]["name"], "greet", packet)
        self.assertIs(packet.get("complete"), True, packet)
        trimmed = [text for text in texts if text.startswith("plain_text_trimmed=")]
        self.assertEqual(trimmed, ["plain_text_trimmed=2"], texts)
        self.assertTrue(texts[1].startswith("Repository source lines."), texts)
        tiny, = self.session([("tools/call", {"name": "task_context", "arguments": {
            "query": "greet", "plain_text": True, "budget": {"bytes": 256}}})])
        self.assertIn("error", tiny, tiny)
        self.assertEqual(tiny["error"]["data"]["error"], "budget_too_small", tiny)

    def test_omitted_name_storage_stays_bounded(self):
        for i in range(90):
            self.write(f"crate-{i:03}/a.py", "value = 1\n")
            self.write(f"crate-{i:03}/b.py", "value = 2\n")
        packet = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "16384")
        self.assertEqual(len(packet.get("modules", [])), 24, packet)
        self.assertEqual(packet.get("modules_omitted"), 66, packet)
        self.assertEqual(packet.get("subsystems_omitted"), 58, packet)
        self.assertNotIn("modules_omitted_at_least", packet)
        self.assertNotIn("subsystems_omitted_at_least", packet)

    def test_omitted_name_hash_cap_marks_lower_bound(self):
        for i in range(160):
            self.write(f"crate-{i:03}/a.py", "value = 1\n")
            self.write(f"crate-{i:03}/b.py", "value = 2\n")
        packet = self.cli("task_context", "--query", "architecture overview", "--budget-bytes", "16384")
        self.assertEqual(len(packet.get("modules", [])), 24, packet)
        self.assertEqual(packet.get("modules_omitted"), 136, packet)
        self.assertIs(packet.get("modules_omitted_at_least"), True, packet)
        self.assertGreaterEqual(packet.get("modules_omitted"), 128, packet)
        self.assertEqual(packet.get("subsystems_omitted"), 128, packet)
        self.assertNotIn("subsystems_omitted_at_least", packet)

    def caller_key(self, row):
        return (row["path"], row.get("call_line"), row.get("symbol"))

    def write_graph_skipped_caller(self):
        # A syntax error keeps this caller on the query-time walk and out of the stored graph.
        path = "zz_" + ("very_long_caller_file_name_" * 3) + "budget.py"
        symbol = "use_" + ("very_long_caller_symbol_name_" * 2) + "end"
        self.write(path, f"from app import helper\n\ndef {symbol}()\n    return helper()\n")
        return path, symbol

    def test_refresh_more_caller_readded_by_graph_is_not_omitted(self):
        self.write("app.py", "def helper():\n    return 1\n")
        self.write("c0.py", "from app import helper\n\ndef use0():\n    return helper()\n")
        self.write("c1.py", "from app import helper\n\ndef use1():\n    return helper()\n")
        self.write("c2.py", "from app import helper\n\ndef use2():\n    helper()\n    return helper()\n")
        skipped, symbol = self.write_graph_skipped_caller()
        self.write("note.py", "def helper_note():\n    return 0\n")
        universe = {
            ("c0.py", 4, "use0"),
            ("c1.py", 4, "use1"),
            ("c2.py", 4, "use2"),
            ("c2.py", 5, "use2"),
            (skipped, 4, symbol),
        }
        dropped = self.cli("task_context", "--query", "helper", "--budget-bytes", "680")
        self.assertEqual(dropped.get("callers") or [], [], dropped)
        self.assertEqual(dropped.get("callers_omitted"), 5, dropped)
        self.assertIs(dropped.get("complete"), False, dropped)
        self.assertTrue(dropped.get("more"), dropped)
        packet = self.cli("task_context", "--query", "helper", "--budget-bytes", "690")
        kept_rows = packet.get("callers") or []
        kept = [self.caller_key(row) for row in kept_rows]
        self.assertEqual(kept, [("c0.py", 4, "use0")], packet)
        self.assertEqual(kept.count(("c0.py", 4, "use0")), 1, packet)
        self.assertNotIn(("c0.py", 4, "use0"), universe - set(kept), packet)
        self.assertEqual(packet.get("callers_omitted"), 4, packet)
        self.assertIs(packet.get("complete"), False, packet)
        self.assertTrue(packet.get("more"), packet)
        self.assertEqual(len(kept) + packet.get("callers_omitted"), 5, packet)
        self.assertNotIn((skipped, 4, symbol), set(kept), packet)
        wide = self.cli("task_context", "--query", "helper", "--budget-bytes", "4096")
        graph_rows = [row for row in (wide.get("callers") or [])
                      if (row.get("path"), row.get("call_line"), row.get("symbol")) == ("c2.py", 5, "use2")]
        self.assertTrue(graph_rows, wide)
        self.assertTrue(all("hop" in row for row in graph_rows), wide)
        self.assertNotIn("callers_omitted_at_least", packet)

    def test_graph_new_caller_does_not_restore_an_omitted_caller(self):
        self.write("app.py", "def helper():\n    return 1\n")
        self.write("c0.py", "from app import helper\n\ndef use0():\n    helper()\n    return helper()\n")
        self.write("c1.py", "from app import helper\n\ndef use1():\n    return helper()\n")
        skipped, symbol = self.write_graph_skipped_caller()
        packet = self.cli("task_context", "--query", "helper", "--budget-bytes", "1647")
        kept_rows = packet.get("callers") or []
        kept = [self.caller_key(row) for row in kept_rows]
        self.assertEqual(kept, [("c0.py", 4, "use0"), ("c1.py", 4, "use1"), ("c0.py", 5, "use0")], packet)
        self.assertEqual(len(kept), len(set(kept)), packet)
        self.assertNotIn((skipped, 4, symbol), set(kept), packet)
        self.assertIn(("c0.py", 5, "use0"), set(kept), packet)
        self.assertEqual(packet.get("callers_omitted"), 1, packet)
        self.assertIs(packet.get("complete"), False, packet)
        self.assertEqual(len(kept) + packet.get("callers_omitted"), 4, packet)
        self.assertNotIn("callers_omitted_at_least", packet)

    def test_omitted_caller_cap_marks_lower_bound(self):
        self.write("app.py", "def helper():\n    return 1\n")
        for i in range(140):
            self.write(f"c{i:03}.py", f"from app import helper\n\ndef use{i:03}():\n    return helper()\n")
        packet = self.cli("task_context", "--query", "helper", "--budget-bytes", "4096")
        kept = packet.get("callers") or []
        self.assertLessEqual(len(kept), 64, packet)
        self.assertGreaterEqual(packet.get("callers_omitted", 0), 64, packet)
        self.assertIs(packet.get("callers_omitted_at_least"), True, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def test_caller_cap_keeps_lower_bound_when_omitted_is_zero(self):
        # 193 callers pass the 64+64+64 storage cap. A wide budget can still show every caller.
        self.write("app.py", "def helper():\n    return 1\n")
        for i in range(193):
            self.write(f"c{i:03}.py", f"from app import helper\n\ndef use{i:03}():\n    return helper()\n")
        packet = self.cli("task_context", "--query", "helper", "--budget-bytes", "131072")
        kept = packet.get("callers") or []
        self.assertEqual(len(kept), 193, packet)
        self.assertEqual(len({self.caller_key(row) for row in kept}), 193, packet)
        self.assertEqual(packet.get("callers_omitted"), 0, packet)
        self.assertIs(packet.get("callers_omitted_at_least"), True, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def test_extra_tier_caller_readd_stays_exact(self):
        # Callers past the first 64 are stored by hash. Adding the same caller again
        # must not mark the omitted count approximate when every caller is shown.
        self.write("app.py", "def helper():\n    return 1\n")
        for i in range(80):
            self.write(f"c{i:03}.py", f"from app import helper\n\ndef use{i:03}():\n    return helper()\n")
        packet = self.cli("task_context", "--query", "helper", "--budget-bytes", "131072")
        kept = packet.get("callers") or []
        self.assertEqual(len(kept), 80, packet)
        self.assertNotIn("callers_omitted", packet)
        self.assertNotIn("callers_omitted_at_least", packet)
        self.assertEqual(len(packet.get("importers") or []), 8, packet)
        self.assertEqual(packet.get("importers_omitted"), 72, packet)
        self.assertIs(packet.get("complete"), False, packet)

    def test_refresh_more_recounts_removed_rows(self):
        body = "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(24))
        self.write("many.py", body)
        first = self.cli("task_context", "--query", "item", "--budget-bytes", "700")
        kept = len(first.get("definitions", []))
        omitted = first.get("definitions_omitted", 0)
        self.assertEqual(kept + omitted, 24, first)
        if first.get("complete") is True:
            self.assertNotIn("more", first)
            self.assertFalse(any(key.endswith("_omitted") for key in first), first)
        else:
            self.assertTrue(first.get("more") or omitted, first)
            self.assertIs(first.get("complete"), False, first)
        seen = kept
        packet = first
        for _ in range(24):
            if not packet.get("more"):
                break
            packet = self.cli("task_context", "--query", "item", "--more", packet["more"], "--budget-bytes", "700")
            seen += len(packet.get("definitions", []))
            if packet.get("complete") is True:
                self.assertNotIn("more", packet)
                self.assertFalse(any(key.endswith("_omitted") for key in packet), packet)
        self.assertEqual(seen, 24, packet)
        self.assertIs(packet.get("complete"), True, packet)

    def test_focus_returns_a_capped_compact_line(self):
        self.write("src/main.cpp", "int main() { return 0; } // entry\n")
        for i in range(8):
            self.write(f"src/extra_{i}.cpp", f"int entry_{i}() {{ return {i}; }} // entry main\n")
        packet = self.cli("context", "--task", "main entry", "--compact", "--grouped", "--budget-bytes", "8192")
        cited = []
        current = None
        for row in packet["rows"]:
            if len(row) == 3:
                current = row[0]
            if current not in cited:
                cited.append(current)
        missing = [f"src/extra_{i}.cpp" for i in range(8) if f"src/extra_{i}.cpp" not in cited]
        self.assertTrue(missing, packet)
        focused = self.cli(
            "context", "--task", "main entry", "--compact", "--grouped",
            "--focus", f"{missing[0]}:1", "--budget-bytes", "8192")
        self.assertEqual(focused["rows"][0][0], missing[0], focused)
        tight = self.run_cli("context", "--task", "main entry", "--compact", "--budget-bytes", "280")
        if tight.returncode == 0:
            self.assertLessEqual(len(tight.stdout), 280, tight.stdout)
            packed = json.loads(tight.stdout)
            self.assertGreaterEqual(packed.get("omitted", 0), 0, packed)

    def test_named_file_match_is_not_a_raw_substring(self):
        self.write("app.py", "int main() { return 0; } // entry\n")
        self.write("myapp.py", "int main() { return 1; } // entry\n")
        packet = self.cli("context", "--task", "myapp.py main entry", "--compact", "--budget-bytes", "8192")
        self.assertEqual(packet["lines"][0][0], "myapp.py", packet)


if __name__ == "__main__":
    unittest.main()
