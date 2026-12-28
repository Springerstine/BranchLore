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
        self.assertEqual(len(packet["definitions"]), 32)
        self.assertEqual(packet["definitions_omitted"], 8)
        self.assertEqual(self.call("task_context", query="item", budget={"bytes": 16384})["definitions_omitted"], 8)
        headings = "".join(f"# Head {i:02d}\nshared heading text\n\n" for i in range(40))
        self.write("docs/heads.md", headings)
        sections = self.cli("task_context", "--query", "Head", "--budget-bytes", "16384")
        self.assertEqual(len(sections["sections"]), 32)
        self.assertEqual(sections["sections_omitted"], 8)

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


if __name__ == "__main__":
    unittest.main()
