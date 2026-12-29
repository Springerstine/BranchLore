import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "eval"))
from completeness import cited_files, grade, load_suite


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


if __name__ == "__main__":
    unittest.main()
