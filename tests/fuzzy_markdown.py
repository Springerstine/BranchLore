#!/usr/bin/env python3
"""Fuzzy symbol candidates and Markdown heading sections, on the CLI and MCP, within the budget."""
import json
import unittest

from support import ProjectTest

CODE = """\
def get_user():
    return 1

def fetchUser():
    return get_user()

def other():
    return 2
"""

ADR = """\
# Store retries
Intro line.

## Context
Why this exists.

```
# not a heading
still code
```

~~~
## also ignored
~~~

## Decision
Use a bounded retry.

### Detail
Keep the budget.

## Status
Accepted.
"""


class FuzzyMarkdown(ProjectTest):
    def packet_bytes(self, result):
        self.assertTrue(result.stdout.endswith(b"\n"))
        self.assertLessEqual(len(result.stdout), 4096)
        return json.loads(result.stdout)

    def test_fuzzy_ranks_and_never_picks_one_guess(self):
        self.write("app.py", CODE)
        for op, extra in (("slice", []), ("impact", ["--hops", "1"])):
            with self.subTest(op=op):
                answer = self.cli(op, "--symbol", "getUser", *extra)
                self.assertEqual(answer["match"], "fuzzy")
                self.assertNotIn("text", answer)
                names = [row["symbol"] for row in answer["definitions"]]
                self.assertEqual(names[0], "get_user")
                self.assertTrue(all(row["match"] == "fuzzy" for row in answer["definitions"]))
                self.assertEqual(self.call("read_symbol" if op == "slice" else "impact", symbol="getUser",
                                           **({} if op == "slice" else {"hops": 1})), answer)
        exact = self.cli("slice", "--symbol", "get_user")
        self.assertNotIn("match", exact)
        self.assertEqual(exact["text"], "def get_user():\n    return 1")
        prefix = self.cli("slice", "--symbol", "get")
        self.assertEqual(prefix["match"], "fuzzy")
        self.assertEqual([row["symbol"] for row in prefix["definitions"]], ["get_user"])
        token = self.cli("impact", "--symbol", "User")
        self.assertEqual({row["symbol"] for row in token["definitions"]}, {"get_user", "fetchUser"})
        self.cli("slice", "--symbol", "zzzz_missing", error="symbol_not_found")

    def test_path_and_explain_return_fuzzy_candidates(self):
        self.write("app.py", CODE)
        explained = self.cli("explain", "--symbol", "getUser", "--budget-bytes", "16384")
        self.assertEqual(explained["structure"]["match"], "fuzzy")
        self.assertEqual(explained["structure"]["candidates"][0]["symbol"], "get_user")
        self.assertEqual(explained["structure"]["result"], "unknown")
        mcp = self.call("context", task="getUser", view="explain", budget={"bytes": 16384})
        self.assertEqual(mcp["structure"]["candidates"], explained["structure"]["candidates"])
        path = self.cli("path", "--from", "FetchUser", "--to", "get_user", "--budget-bytes", "16384")
        self.assertEqual(path["structure"]["match"], "fuzzy")
        self.assertEqual(path["structure"]["candidates"][0]["symbol"], "fetchUser")
        mcp_path = self.call("context", task="FetchUser", view="path", to="get_user", budget={"bytes": 16384})
        self.assertEqual(mcp_path["structure"]["candidates"][0]["symbol"], "fetchUser")
        known = self.cli("explain", "--symbol", "get_user", "--budget-bytes", "16384")
        self.assertNotEqual(known["structure"].get("match"), "fuzzy")

    def test_fuzzy_respects_budget_secrets_and_fresh_bytes(self):
        self.write("app.py", CODE)
        result = self.run_cli("slice", "--symbol", "get")
        packet = self.packet_bytes(result)
        self.assertEqual(packet["match"], "fuzzy")
        secret, name = "q7Lr" + "9TzK2mWx" * 4, "api" + "_key"
        self.write("hidden.py", f"def get_secret():\n    {name} = '{secret}'\n")
        hidden = self.run_cli("slice", "--symbol", "get_secre")
        self.assertEqual(hidden.returncode, 1)
        self.assertEqual(json.loads(hidden.stderr)["error"], "symbol_not_found")
        self.assertNotIn(secret.encode(), hidden.stdout + hidden.stderr)
        self.assertNotIn(b"get_secret", hidden.stdout + hidden.stderr)
        self.write("app.py", "def other():\n    return 2\n")
        after = self.cli("slice", "--symbol", "getUser", error="symbol_not_found")
        self.assertEqual(after["error"], "symbol_not_found")

    def test_markdown_outline_line_and_symbol(self):
        self.write("docs/adr.md", ADR)
        outline = self.cli("slice", "--path", "docs/adr.md")
        self.assertEqual(outline["kind"], "document")
        self.assertEqual([(h["heading"], h["level"], h["start_line"], h["end_line"]) for h in outline["headings"]],
                         [("Store retries", 1, 1, 23), ("Context", 2, 4, 15), ("Decision", 2, 16, 21),
                          ("Detail", 3, 19, 21), ("Status", 2, 22, 23)])
        self.assertEqual(self.call("read_symbol", path="docs/adr.md"), outline)
        nested = self.cli("slice", "--path", "docs/adr.md", "--line", 20)
        self.assertEqual((nested["symbol"], nested["kind"], nested["start"], nested["end"]),
                         ("Detail", "document", 19, 21))
        self.assertIn("Keep the budget.", nested["text"])
        outer = self.cli("slice", "--path", "docs/adr.md", "--line", 20, "--outer", 1)
        self.assertEqual(outer["symbol"], "Decision")
        exact = self.cli("slice", "--path", "docs/adr.md", "--symbol", "Decision")
        self.assertEqual(exact["text"].splitlines()[0], "## Decision")
        self.assertNotIn("match", exact)
        fuzzy = self.cli("slice", "--path", "docs/adr.md", "--symbol", "decis")
        self.assertEqual(fuzzy["match"], "fuzzy")
        self.assertEqual(fuzzy["headings"][0]["heading"], "Decision")
        self.assertEqual(self.call("read_symbol", path="docs/adr.md", symbol="decis"), fuzzy)
        fenced = [h["heading"] for h in outline["headings"]]
        self.assertNotIn("not a heading", fenced)
        self.assertNotIn("also ignored", fenced)

    def test_markdown_edit_budget_and_stale_bytes(self):
        self.write("notes.markdown", ADR)
        first = self.cli("slice", "--path", "notes.markdown")
        self.write("notes.markdown", ADR.replace("## Status", "## Outcome"))
        second = self.cli("slice", "--path", "notes.markdown")
        self.assertEqual(second["headings"][-1]["heading"], "Outcome")
        self.assertNotEqual(first["snapshot"], second["snapshot"])
        small = self.run_cli("slice", "--path", "notes.markdown", "--symbol", "Decision", "--budget-bytes", "4096")
        packet = self.packet_bytes(small)
        self.assertTrue(packet["complete"] or packet["next"]["line"] > packet["start"])
        tiny = self.run_cli("slice", "--path", "notes.markdown", "--budget-bytes", "80")
        self.assertEqual(tiny.returncode, 1)
        self.assertEqual(json.loads(tiny.stderr)["error"], "budget_too_small")
        self.write("secret.md", "token = '" + ("a1B2c3D4" * 4) + "'\n# Hidden\n")
        self.cli("slice", "--path", "secret.md", error="blocked_path")

    def test_markdown_closing_hashes_and_tab_indent(self):
        self.write("lang.md", "# C#\ncode\n# Title ###\nmore\n\t# hidden\n\t```\n# Visible\nend\n")
        outline = self.cli("slice", "--path", "lang.md")
        self.assertEqual([h["heading"] for h in outline["headings"]], ["C#", "Title", "Visible"])
        csharp = self.cli("slice", "--path", "lang.md", "--symbol", "C#")
        self.assertEqual(csharp["text"].splitlines()[0], "# C#")
        self.assertNotIn("match", csharp)
        title = self.cli("slice", "--path", "lang.md", "--symbol", "Title")
        self.assertEqual(title["text"].splitlines()[0], "# Title ###")
        self.assertEqual(self.call("read_symbol", path="lang.md", symbol="C#"), csharp)

    def test_path_and_explain_note_omitted_fuzzy_candidates(self):
        self.write("many.py", "".join(f"def item_{i:02d}():\n    return {i}\n\n" for i in range(70)))
        explained = self.cli("explain", "--symbol", "item", "--budget-bytes", "16384")
        self.assertEqual(explained["structure"]["match"], "fuzzy")
        self.assertEqual(len(explained["structure"]["candidates"]), 64)
        self.assertEqual(explained["structure"]["candidates_omitted"], 6)
        mcp = self.call("context", task="item", view="explain", budget={"bytes": 16384})
        self.assertEqual(mcp["structure"]["candidates"], explained["structure"]["candidates"])
        self.assertEqual(mcp["structure"]["candidates_omitted"], 6)
        path = self.cli("path", "--from", "item", "--to", "item_00", "--budget-bytes", "16384")
        self.assertEqual(len(path["structure"]["candidates"]), 64)
        self.assertEqual(path["structure"]["candidates_omitted"], 6)
        mcp_path = self.call("context", task="item", view="path", to="item_00", budget={"bytes": 16384})
        self.assertEqual(mcp_path["structure"]["candidates_omitted"], 6)
        toward = self.cli("path", "--from", "item_00", "--to", "item", "--budget-bytes", "16384")
        self.assertEqual(len(toward["structure"]["to_candidates"]), 64)
        self.assertEqual(toward["structure"]["to_candidates_omitted"], 6)


if __name__ == "__main__":
    unittest.main()
