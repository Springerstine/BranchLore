import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "eval"))
from compare import prefix, score, tool_fit
from exact_edit import replace_exact
from self_bench import check_citations
from token_bench import decode_rows, reduced, required_read


class ExactEdit(unittest.TestCase):
    def test_preserves_unmatched_bytes(self):
        source = b"\xef\xbb\xbfstart\r\n\told  \r\nend"
        result = replace_exact(source, expected=source, old="\told  ", new="\tcaf\u00e9 ")
        self.assertEqual(result, b"\xef\xbb\xbfstart\r\n\tcaf\xc3\xa9 \r\nend")

    def test_refuses_stale_snapshot_even_when_match_is_unique(self):
        with self.assertRaisesRegex(ValueError, "stale_snapshot"):
            replace_exact(b"old\nchanged\n", expected=b"old\noriginal\n", old="old", new="new")

    def test_refuses_no_op_but_allows_deletion(self):
        source = b"remove me\nkeep me\n"
        with self.assertRaisesRegex(ValueError, "unchanged_replacement"):
            replace_exact(source, expected=source, old="remove me", new="remove me")
        self.assertEqual(replace_exact(source, expected=source, old="remove me\n", new=""),
                         b"keep me\n")

    def test_requires_one_exact_match(self):
        for source, old, error in (
            (b"old", "", "empty_match"),
            (b"\told\r\n", "    old\r\n", "match_not_found"),
            (b"old\r\n", "old\n", "match_not_found"),
            (b"old\nold\n", "old", "ambiguous_match"),
            (b"ababa", "aba", "ambiguous_match"),
        ):
            with self.subTest(source=source, old=old), self.assertRaisesRegex(ValueError, error):
                replace_exact(source, expected=source, old=old, new="new")


class Evaluation(unittest.TestCase):
    def test_grouped_benchmark_requires_path_and_no_duplicate_context(self):
        rows = [["a", 2, "one\ntwo"], [4, "three"], ["b", 2, "four"]]
        self.assertEqual(decode_rows(rows), [rows[0], ["a", 4, "three"], rows[2]])
        for invalid in ([[1, "missing path"]], [rows[0], [3, "two"]]):
            with self.assertRaises(ValueError):
                decode_rows(invalid)

    def test_token_regression_checks_schema_and_lookup_separately(self):
        self.assertFalse(reduced(dict(normal=50, compact=20), dict(normal=100, compact=100)))
        self.assertFalse(reduced(dict(normal=50, compact=51), dict(normal=100, compact=40)))
        self.assertTrue(reduced(dict(normal=50, compact=20), dict(normal=100, compact=40)))

    def test_token_lookup_charges_only_needed_followup(self):
        source = ["before", "target", "after"]
        center = [["a", 2, "target"]]
        full = [["a", 1, "before\ntarget\nafter"]]
        self.assertEqual(required_read("a", source, 2, 1, center), "a:1:before\na:2:target\na:3:after\n")
        self.assertEqual(required_read("a", source, 2, 1, full), "")
        with self.assertRaisesRegex(ValueError, "missing target"):
            required_read("a", source, 2, 1, [["b", 2, "target"]])
        with self.assertRaisesRegex(ValueError, "incorrect source"):
            required_read("a", source, 2, 1, [["a", 1, "wrong\ntarget\nafter"]])

    def test_self_benchmark_requires_current_implementation_line(self):
        root = Path(__file__).resolve().parents[1]
        target = "eval/exact_edit.py"
        task = "ambiguous_match"
        lines = (root / target).read_text().splitlines()
        number = next(i for i, line in enumerate(lines, 1) if task in line)
        span = dict(path=target, start=number, end=number, text=lines[number - 1])
        self.assertEqual(check_citations(root, [span], target, task), 1)
        with self.assertRaisesRegex(ValueError, "missing implementation"):
            check_citations(root, [span], "tests/evaluation.py", task)
        with self.assertRaisesRegex(ValueError, "invalid citation"):
            check_citations(root, [span, dict(span, text="wrong")], target, task)

    def test_tool_fit_counts_retries_and_independent_edits(self):
        rows = [
            dict(exposed=True, retrieval=["packet", "tool_error", "relevant"],
                 edits=["stale_snapshot", "accepted"], exhausted=False, schema_tokens=90),
            dict(exposed=True, retrieval=["malformed"], edits=[], exhausted=True, schema_tokens=80),
            dict(exposed=True, retrieval=[], edits=[], exhausted=False, schema_tokens=80),
            dict(exposed=False, retrieval=[], edits=["accepted"], exhausted=False, schema_tokens=0),
        ]
        result = tool_fit(rows)
        self.assertEqual(result["attempts"], 4)
        self.assertEqual(result["exposed_without_call"], 1)
        self.assertEqual(result["attempted_retrieval"], 2)
        self.assertEqual(result["valid_calls"], 3)
        self.assertEqual(result["successful_packets"], 2)
        self.assertEqual(result["retrieval"]["tool_error"], 1)
        self.assertEqual(result["relevant_attempts"], 1)
        self.assertEqual(result["attempts_with_accepted_edit"], 2)
        self.assertEqual(result["edit_attempts"], 3)
        self.assertEqual(result["relevant_and_edited_attempts"], 1)
        self.assertEqual(result["edits"]["stale_snapshot"], 1)
        self.assertEqual(result["schema_tokens"], 250)
        self.assertEqual(result["exhausted"], 1)
        rows[1]["schema_tokens"] = None
        self.assertIsNone(tool_fit(rows)["schema_tokens"])

    def test_tool_fit_rejects_inconsistent_or_private_fields(self):
        row = dict(exposed=False, retrieval=[], edits=[], exhausted=False, schema_tokens=0)
        for change in (dict(retrieval=["relevant"]), dict(edits=["other"]),
                       dict(exposed=1), dict(prompt="not telemetry"), dict(schema_tokens=True)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "row 1"):
                tool_fit([dict(row, **change)])

    def test_host_usage_counts_failed_attempts_without_double_counting(self):
        request = dict(input_tokens=916, cached_input_tokens=566, output_tokens=64,
                       generation_tokens=0, total_tokens=980, failed=False)
        failure = dict(input_tokens=50, cached_input_tokens=0, output_tokens=2,
                       generation_tokens=3, total_tokens=55, failed=True)
        row = dict(exposed=True, retrieval=["relevant"], edits=["accepted"],
                   schema_tokens=78, exhausted=False, requests=[request])
        retry = dict(row, retrieval=["tool_error"], edits=[], requests=[failure, request])
        usage = tool_fit([row, retry])["agent_usage"]
        self.assertEqual((usage["requests"], usage["failed_requests"]), (3, 1))
        self.assertEqual(usage["fresh_input_tokens"], 750)
        self.assertEqual(usage["cached_input_tokens"], 1132)
        self.assertEqual(usage["total_tokens"], 2015)
        self.assertEqual(usage["tokens_per_edited_attempt"], 2015)
        self.assertIsNone(tool_fit([retry])["agent_usage"]["tokens_per_edited_attempt"])
        self.assertIsNone(tool_fit([row, dict(retry, requests=[None, request])])["agent_usage"])
        del retry["requests"]
        self.assertIsNone(tool_fit([row, retry])["agent_usage"])

    def test_host_usage_rejects_inconsistent_totals_and_content(self):
        request = dict(input_tokens=100, cached_input_tokens=20, output_tokens=10,
                       generation_tokens=2, total_tokens=112, failed=False)
        row = dict(exposed=True, retrieval=[], edits=[], schema_tokens=80, exhausted=False)
        for change in (dict(cached_input_tokens=101), dict(total_tokens=132), dict(input_tokens=True),
                       dict(failed=1), dict(prompt="private"), dict(input_tokens=60, total_tokens=72)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "row 1"):
                tool_fit([dict(row, requests=[dict(request, **change)])])

    def attempts(self):
        return [dict(family=family, task="task", session="cold", solver="fixture", seed=1,
                     budget=100, verified=True, calls=5 if variant == "baseline" else 4,
                     input_tokens=90 if variant == "baseline" else 65, output_tokens=6,
                     generation_tokens=4, regressions=0, harmful=0, missed=0, elapsed_ms=50,
                     review_ms=0, variant=variant)
                for family in ("a", "b") for variant in ("baseline", "candidate")]

    def test_exact_repair_targets_need_a_predeclared_sample_size(self):
        rows = self.attempts()
        self.assertEqual(score(rows)["repair_gates"]["candidate"]["status"], "inconclusive")
        result = score(rows, min_families=2)
        gate = result["repair_gates"]["candidate"]
        self.assertEqual(gate["status"], "supported")
        self.assertEqual(gate["checks"]["token_reduction_pct"]["observed"], 25)
        self.assertEqual(gate["checks"]["call_reduction_pct"]["interval_95pct"], [20, 20])
        self.assertEqual(score(rows, min_families=3)["repair_gates"]["candidate"]["status"], "inconclusive")

    def test_cost_savings_do_not_override_quality_or_uncertainty(self):
        rows = self.attempts()
        rows[1]["input_tokens"] -= 10
        rows[3]["input_tokens"] += 10
        gate = score(rows, min_families=2)["repair_gates"]["candidate"]
        self.assertTrue(gate["checks"]["token_reduction_pct"]["met"])
        self.assertEqual(gate["status"], "inconclusive")
        for field in ("regressions", "harmful", "missed"):
            with self.subTest(field=field):
                rows = self.attempts()
                rows[1][field] = 1
                gate = score(rows, min_families=2)["repair_gates"]["candidate"]
                self.assertFalse(gate["checks"][f"{field}_per_attempt_change"]["met"])
                self.assertEqual(gate["status"], "not_met")

    def test_multiple_variants_are_matched_and_order_independent(self):
        rows = self.attempts()
        rows.extend([dict(row, variant="other", calls=5) for row in rows if row["variant"] == "candidate"])
        gates = score(rows, min_families=2)["repair_gates"]
        self.assertEqual(gates["candidate"]["status"], "supported")
        self.assertEqual(gates["other"]["status"], "not_met")
        self.assertEqual(gates, score(rows[::-1], min_families=2)["repair_gates"])
        with self.assertRaises(ValueError):
            score(rows, min_families=1)
        rows[0]["seed"] = True
        with self.assertRaisesRegex(ValueError, "row 1: invalid seed"):
            score(rows)

    def test_zero_baseline_and_failed_attempt_costs(self):
        rows = self.attempts()
        rows[0]["calls"] = rows[2]["calls"] = 0
        gate = score(rows, min_families=2)["repair_gates"]["candidate"]
        self.assertIsNone(gate["checks"]["call_reduction_pct"]["observed"])
        self.assertEqual(gate["status"], "inconclusive")
        rows[1]["verified"] = False
        gate = score(rows, min_families=2)["repair_gates"]["candidate"]
        self.assertEqual(gate["checks"]["token_reduction_pct"]["observed"], -50)
        self.assertFalse(gate["checks"]["resolution_change"]["met"])
        self.assertEqual(gate["status"], "not_met")

    def test_all_attempts_count(self):
        rows = [dict(family=family, task="task", session="cold", solver="fixture", seed=1,
                     budget=100, verified=variant == "baseline" and family == "a", calls=2,
                     input_tokens=10, output_tokens=2, generation_tokens=3, regressions=0,
                     harmful=0, missed=0, elapsed_ms=50, review_ms=0, variant=variant)
                for family in ("a", "b") for variant in ("baseline", "candidate")]
        result = score(rows)
        metrics = result["variants"]
        self.assertEqual(metrics["baseline"]["tokens_per_fix"], 30)
        self.assertEqual(metrics["baseline"]["calls_per_fix"], 4)
        self.assertIsNone(metrics["candidate"]["tokens_per_fix"])
        checks = result["repair_gates"]["candidate"]["checks"]
        self.assertIsNone(checks["token_reduction_pct"]["met"])
        self.assertIsNone(checks["call_reduction_pct"]["interval_95pct"])
        with self.assertRaises(ValueError):
            score(rows[:-1])

    def test_prefix_requires_matched_telemetry(self):
        rows = [dict(project="fixture", task="same", seed=1, model="local", tokenizer="local",
                     format="plain", span_set_digest="same", temperature=temp, order=order,
                     reused_tokens=0 if temp == "cold" else 100, total_tokens=200,
                     prefill_ms=3, ttft_ms=5, verified=True)
                for temp in ("cold", "warm") for order in ("canonical", "relevance", "stable_first")]
        self.assertEqual(prefix(rows)["warm"]["canonical"]["reused_tokens"], 100)
        rows[0]["span_set_digest"] = "different"
        with self.assertRaises(ValueError):
            prefix(rows)


if __name__ == "__main__":
    unittest.main()
