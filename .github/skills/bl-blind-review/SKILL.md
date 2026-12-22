---
name: bl-blind-review
description: Prepare or audit independent blinded review of anonymous BranchLore repair submissions and withheld checks without exposing treatment or claiming unobserved verification.
---

# Keep the reviewer blind

Apply the [boundaries](../branchlore/references/boundaries.md). Use only the
authorized reviewer packet: anonymous ID, task, issue, pre-fix parent,
submitted diff and withheld checks. Do not read condition keys, costs,
solver logs, later history or reference application fixes. If already
exposed, disclose that and defer the independent judgment to a fresh reviewer.

1. Check IDs and parent identities, patch scope and test independence.
   Applying a patch cleanly proves only applicability. Do not run project
   commands, change the checkout, or execute a submitted diff.
2. Request independent reports from the authorized external verifier:
   original issue reproduced before, same hidden checks passed after,
   previously passing checks preserved. Separate setup failure, flaky checks
   and under-specified requirements from incorrect behavior.
3. Assess intent, unintended effects and valid alternative implementations
   without requiring textual similarity. Record active review time, evidence
   and unresolved observations. Preserve nulls. Human acceptance is not an
   agent inference. Lock judgments before unblinding.

Return anonymous outcomes: `fails_before`, `passes_after`, `regressions`,
`reviewer_accepts`, `review_ms`, `notes`. A pass needs all three affirmative
judgments and zero regressions. Do not infer harmful or missed guidance
from a patch alone. The study owner retains unsuccessful empty submissions.
