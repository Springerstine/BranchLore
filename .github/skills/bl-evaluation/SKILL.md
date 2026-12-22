---
name: bl-evaluation
description: Run BranchLore frozen retrieval comparisons or score independent JSONL repair outcomes, paired family bootstrap intervals and release thresholds.
---

# Choose the right denominator

Apply the [boundaries](../branchlore/references/boundaries.md). Inspect
[compare.py](../../../eval/compare.py) and [outcome rules](../../../README.md#independent-repair-outcomes).
Keep three streams separate:

- **Localization:** run `python3 eval/compare.py --exe build/repomem`. Respect
  the [frozen manifest](../../../eval/blind.json) digest. Report cited locations,
  answerless cases, packet bytes and timing. No repair denominator exists.
- **Pilot:** report attempts, no-patch runs, tool adoption and failures.
  Do not fill in missing independent ratings or call unreviewed patches fixes.
- **Confirmatory:** check the original schedule for missing whole pairs, then
  require matched variants for each family/task/seed/session/solver/budget.
  Reconcile [costs](../bl-telemetry/SKILL.md) and independently locked ratings.
  Run `python3 eval/compare.py --attempts FILE.jsonl --min-families N` with
  the actual predeclared N, never an after-the-fact minimum.

Include failed costs in total tokens and calls divided by verified fixes.
Undefined ratios stay null. Check 25% token and 20% call reductions, resolution,
regressions, harmful and missed guidance. Inspect each family-bootstrap
interval and reason; they are not a joint guarantee. No minimum means no
support verdict. Report `not_met`, `inconclusive` or `supported` only within
the scored population. Test scorer changes with `python3 -B tests/evaluation.py`.
