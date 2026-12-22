import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "eval"))
from compare import prefix, score


class Evaluation(unittest.TestCase):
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
