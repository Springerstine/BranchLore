---
name: bl-review
description: Review a BranchLore implementation or proposed change for correctness, regressions and missing proof. Not for scoring anonymous solver submissions.
---

# Review from a consumer's perspective

Apply the [boundaries](../branchlore/references/boundaries.md). Establish
the exact change and intended behavior from the supplied patch or files.
Do not assume this workspace has Git history. Stay read-only for a review.

1. Trace the changed field or operation to its producer, consumer, storage
   lifetime and withdrawal path. Check which feature flags actually reach it.
2. Try a concrete counterexample: identical bytes in another root, a restored
   snapshot with an old handle, a newly introduced name ambiguity, an
   incomplete inventory, a budget edge or a revoked item still in a receipt.
   Pick only cases implicated by the change.
3. Inspect tests for the right observable, not just success. A syntactic
   link is not a verified call; a pending lesson is not guidance; a successful
   benchmark process is not proof of a successful treatment.
4. For each real defect cite a file and line, triggering input, expected
   versus actual outcome, impact, and the smallest [regression check](../bl-verify/SKILL.md).

Lead with actionable findings ordered by impact. Separate pre-existing
limitations and untested assumptions from introduced defects. If none are
substantiated, state coverage and residual risk rather than inventing work.
