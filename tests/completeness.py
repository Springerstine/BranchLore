import json
import os
import subprocess
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "eval"))
from completeness import (
    cited_files,
    count_tokens,
    grade,
    grade_raw,
    load_suite,
    resolve_tokenizer,
    strict_cheaper_failures,
    tokenizer_identity,
    verify_installed_tokenizer,
)


def tokenizer_dir() -> Path | None:
    tokenizer, _private = resolve_tokenizer(None, False)
    return tokenizer


class CompletenessGrader(unittest.TestCase):
    def test_all_needles_required(self):
        facts = [
            {"id": "file", "needles": ["src/core/task_context.cpp"]},
            {"id": "sig", "needles": ["object task_context(", "Database& db"]},
        ]
        miss = grade("src/core/task_context.cpp only", facts)
        self.assertEqual(miss["completeness"], "1/2")
        self.assertFalse(miss["complete"])
        self.assertEqual(miss["missed"][0]["id"], "sig")
        hit = grade(
            "src/core/task_context.cpp\nobject task_context(Database& db, ...)",
            facts,
        )
        self.assertEqual(hit["completeness"], "2/2")
        self.assertTrue(hit["complete"])
        self.assertEqual(hit["missed"], [])

    def test_json_grader_walks_deep_packets_without_recursion(self):
        nested = "leaf"
        for _ in range(1200):
            nested = {"k": nested}
        payload = json.dumps({"text": nested})
        hit = grade(payload, [{"id": "leaf", "needles": ["leaf"]}])
        self.assertTrue(hit["complete"], hit)

    def test_json_aware_grade_reads_escaped_quotes(self):
        facts = [{"id": "quoted", "needles": ['"hello"']}]
        payload = json.dumps({"text": 'say "hello"'})
        self.assertIn('\\"hello\\"', payload)
        self.assertNotIn('"hello"', payload)
        hit = grade(payload, facts)
        self.assertTrue(hit["complete"], hit)
        miss = grade(json.dumps({"text": "say hello"}), facts)
        self.assertFalse(miss["complete"], miss)

    def test_raw_grader_unescapes_mcp_json_quotes(self):
        # Hand-written MCP JSON. This payload does not come from the head build.
        facts = [{"id": "mcp_branch", "needles": ['op->name == "mcp"']}]
        payload = json.dumps({"text": 'if (op->name == "mcp") {'})
        self.assertIn('\\"mcp\\"', payload)
        self.assertNotIn('op->name == "mcp"', payload)
        # The old raw grader matched the escaped payload as a substring.
        old_missing = [needle for needle in facts[0]["needles"] if needle not in payload]
        self.assertEqual(old_missing, ['op->name == "mcp"'])
        hit = grade_raw(payload, facts)
        self.assertTrue(hit["complete"], hit)
        miss = grade_raw(json.dumps({"text": "if (op->name == 0) {"}), facts)
        self.assertFalse(miss["complete"], miss)

    def test_needles_are_literal_not_regex(self):
        facts = [{"id": "dot", "needles": ["a.b"]}]
        self.assertFalse(grade("axb", facts)["complete"])
        self.assertTrue(grade("a.b", facts)["complete"])

    def test_cited_files_keep_existing_paths_only(self):
        root = Path(__file__).resolve().parents[1]
        found = cited_files(
            root,
            'see src/core/task_context.cpp and missing/nope.py and eval/completeness.py',
        )
        self.assertIn("src/core/task_context.cpp", found)
        self.assertIn("eval/completeness.py", found)
        self.assertNotIn("missing/nope.py", found)

    def test_frozen_suite_has_twenty_tasks_and_gold(self):
        suite = load_suite(Path(__file__).resolve().parents[1] / "eval" / "completeness.json")
        self.assertEqual(suite["frozen_branchlore"], "1d6210f5a3b2b34e9dfa3fa84d70162d03e1bfbe")
        self.assertEqual(suite["tokenizer"], "o200k_base")
        self.assertIn("not Grok", suite["tokenizer_note"])
        self.assertEqual(len(suite["repos"]), 5)
        self.assertEqual(len(suite["tasks"]), 20)
        kinds = {(task["repo"], task["kind"]) for task in suite["tasks"]}
        for repo in suite["repos"]:
            for kind in ("orientation", "symbol", "impact", "entrypoint"):
                self.assertIn((repo, kind), kinds)
        for task in suite["tasks"]:
            self.assertTrue(task["gold"])
            self.assertGreaterEqual(len(task["facts"]), 3)
            self.assertTrue(task["without"])
            self.assertTrue(task["with"])
            for fact in task["facts"]:
                self.assertTrue(fact["needles"])
                for needle in fact["needles"]:
                    self.assertIn(needle, task["gold"])

    def test_default_token_count_skips_when_tokenizer_dir_is_absent(self):
        env = {key: value for key, value in os.environ.items() if key != "GPT_TOKENIZER_PATH"}
        previous = os.environ.pop("GPT_TOKENIZER_PATH", None)
        try:
            tokenizer, private = resolve_tokenizer(None, False)
        finally:
            if previous is not None:
                os.environ["GPT_TOKENIZER_PATH"] = previous
        self.assertIsNone(tokenizer)
        self.assertIsNone(private)
        proc = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve().parents[1] / "eval" / "completeness.py"), "--help"],
            capture_output=True,
            env=env,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(b"--install-tokenizer", proc.stdout)
        self.assertIn(b"--strict-cheaper", proc.stdout)
        self.assertNotIn(b"npm ci from eval/tokenizer", proc.stdout)

    def test_strict_cheaper_requires_complete_and_strictly_cheaper(self):
        cheap = {
            "suite_task_count": 1,
            "repos": {
                "Demo": {
                    "demo-symbol": {
                        "id": "demo-symbol",
                        "WITHOUT": {"complete": True, "tokens": 20},
                        "WITH": {"complete": True, "tokens": 10},
                    }
                }
            }
        }
        suite = {"tasks": [{"id": "demo-symbol"}]}
        self.assertEqual(strict_cheaper_failures(cheap, suite), [])
        tied = json.loads(json.dumps(cheap))
        tied["repos"]["Demo"]["demo-symbol"]["WITH"]["tokens"] = 20
        self.assertEqual(
            strict_cheaper_failures(tied, suite),
            ["demo-symbol WITH 20 >= WITHOUT 20"],
        )
        incomplete = json.loads(json.dumps(cheap))
        incomplete["repos"]["Demo"]["demo-symbol"]["WITH"]["complete"] = False
        self.assertEqual(strict_cheaper_failures(incomplete, suite), ["demo-symbol incomplete"])

    def test_strict_cheaper_fails_empty_or_mismatched_task_rows(self):
        suite = {"tasks": [{"id": "demo-symbol"}, {"id": "demo-impact"}]}
        self.assertEqual(strict_cheaper_failures({"repos": {}}, suite), ["empty repos"])
        self.assertEqual(
            strict_cheaper_failures({"repos": {"Demo": {}}}, suite),
            ["empty task rows"],
        )
        short = {
            "repos": {
                "Demo": {
                    "demo-symbol": {
                        "id": "demo-symbol",
                        "WITHOUT": {"complete": True, "tokens": 20},
                        "WITH": {"complete": True, "tokens": 10},
                    }
                }
            }
        }
        failures = strict_cheaper_failures(short, suite)
        self.assertIn("task count 1 != suite 2", failures)
        self.assertIn("demo-impact missing", failures)

    def test_pinned_o200k_counts_are_stable_for_identical_bytes(self):
        tokenizer = tokenizer_dir()
        if tokenizer is None:
            self.skipTest(
                "tokenizer dir absent; skipping token-count step. "
                "Set GPT_TOKENIZER_PATH or pass --install-tokenizer to the eval harness."
            )
        verify_installed_tokenizer(tokenizer)
        identity = tokenizer_identity(tokenizer)
        self.assertEqual(identity["package"], "gpt-tokenizer")
        self.assertEqual(identity["version"], "4.1.2")
        self.assertEqual(identity["encoding"], "o200k_base")
        sample = "XMLHttpRequest src/core/task_context.cpp\n$ cat README.md\n"
        first = count_tokens(sample, tokenizer)
        second = count_tokens(sample, tokenizer)
        self.assertEqual(first, second)
        self.assertEqual(count_tokens("XMLHttpRequest", tokenizer), 3)
        self.assertNotEqual(first, 0)

    def test_configured_tokenizer_path_does_not_fall_back(self):
        missing = Path("/tmp/branchlore-missing-tokenizer-path")
        env = {**os.environ, "GPT_TOKENIZER_PATH": str(missing)}
        proc = subprocess.run(
            ["node", str(Path(__file__).resolve().parents[1] / "eval" / "count_o200k.mjs"), "--identity"],
            capture_output=True,
            env=env,
            check=False,
        )
        self.assertNotEqual(proc.returncode, 0, proc.stdout)
        self.assertIn(b"Configured tokenizer path failed", proc.stderr)
        unset = {key: value for key, value in os.environ.items() if key != "GPT_TOKENIZER_PATH"}
        proc = subprocess.run(
            ["node", str(Path(__file__).resolve().parents[1] / "eval" / "count_o200k.mjs"), "--identity"],
            capture_output=True,
            env=unset,
            check=False,
        )
        self.assertNotEqual(proc.returncode, 0, proc.stdout)
        self.assertIn(b"GPT_TOKENIZER_PATH must point", proc.stderr)


if __name__ == "__main__":
    unittest.main()
