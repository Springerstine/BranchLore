---
name: bl-adr
description: Write BranchLore architecture decision records (ADRs), design notes, RFCs and tradeoff analyses. Separate proposals, accepted decisions and reconstructed rationale from runtime reviewed memory.
---

# Record a decision without inventing its history

Apply the [boundaries](../branchlore/references/boundaries.md). Look for an
existing record, documented constraints and the [architecture trace](../bl-architecture/SKILL.md).
If the repository has no ADR convention, draft in the requested location
or inline. Do not invent a decision date, approving body or numbering scheme.

Use these sections:

- **Title and status.** Name the choice. Mark proposed unless acceptance
  is supported by explicit evidence. Distinguish observed implementation
  from inferred motivation.
- **Context and constraints.** Name the concrete failure or need, affected
  users, evidence links and non-goals. Separate measured facts from hypotheses.
- **Options.** Compare the existing approach and realistic alternatives
  against the same costs, privacy, correctness and compatibility criteria.
- **Decision or recommendation.** State the selected boundary and what it
  rules out. A proposal must not read like a shipped feature.
- **Consequences and verification.** Include the downside, rollout and
  rollback limits, acceptance check, owner if known and trigger to revisit.
  Link a superseding record rather than rewriting a prior decision as if
  it never existed.

For example, to document imported check results versus a local runner,
compare attribution quality and isolation requirements against the
[recorded runner decision](../../../README.md#evaluation-and-release-decision)
and [report adapter](../../../src/adapters/reports.cpp). A declaration
alone cannot establish a passing test. Do not build a runner to draft an ADR.

An ADR neither inserts nor approves a BranchLore lesson. For a requested
pending proposal, use [reviewed memory](../bl-memory/SKILL.md) separately.
