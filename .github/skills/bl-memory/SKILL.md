---
name: bl-memory
description: Design, troubleshoot or draft BranchLore decision proposals, scope and anchors, human review, supersession, drift, audit history and revocation.
---

# Preserve the human decision

Apply the [boundaries](../branchlore/references/boundaries.md). Read the
[revision logic](../../../src/memory/decisions.cpp) and
[proposal example](../../../eval/registry-proposal.json).

For a proposal, separate lesson from rationale. Give a narrow scope, current
defining anchors, a positive example, a look-alike counterexample and the
rejected alternative. Omit CLI-only fields on MCP. Draft unless submission
was requested; submission stops at pending. Never approve for the operator.

For a change, trace **stored status versus returned guidance** across:

- Pending and rejected: inspectable but not guidance. A stale pending proposal
  cannot gain authority. Approval requires human review outside MCP.
- Approved: only relevant, in-scope, current anchors. A defining edit must
  withhold advice and keep review needs visible on another relevant query.
- Supersession: a new pending revision does not replace the old one until
  approved. Retain history. Revoke must also withdraw from continuations.

```sh
python3 tests/memory.py build/repomem Memory.test_review_and_revocation Memory.test_rejection_and_drift Memory.test_supersession
```

Return revision, observed visibility, blocking condition and next human
action. Do not infer approval from repeated agent suggestions.
