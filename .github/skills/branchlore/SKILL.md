---
name: branchlore
description: Route a BranchLore project request across disciplines. Use for a next step, a cross-cutting feature, or help choosing a BranchLore skill. For a specific subsystem use its bl- skill directly.
---

# BranchLore workbench

Read the [operating boundaries](references/boundaries.md). Identify the outcome
the user wants, the observation that would disprove it, and the smallest safe
way to obtain that observation. Use the links as instructions, not a request to
spawn agents. Read only the relevant workflow. A question needs an answer, not
a patch; a failed check needs a reproducer, not a broader rewrite.

## Choose by the decision in front of you

| Request or symptom | Start here | Evidence to carry forward |
|---|---|---|
| What should we build, cut or measure next? | [bl-product](../bl-product/SKILL.md) | User outcome, counterexample, decision threshold |
| Why this boundary? What changes together? | [bl-architecture](../bl-architecture/SKILL.md) | Data flow, invariant, affected readers |
| Reproduce a defect or intermittent failure | [bl-debug](../bl-debug/SKILL.md) | Minimal failing transition |
| C++20 ownership, errors or concurrency | [bl-native](../bl-native/SKILL.md) | Lifetime and failure-path proof |
| CMake, native dependencies, platform support | [bl-build](../bl-build/SKILL.md) | Actual capability matrix |
| Filesystem privacy and offline isolation | [bl-isolation](../bl-isolation/SKILL.md) | Allowed and withheld inputs |
| Git identity, history or file freshness | [bl-snapshot](../bl-snapshot/SKILL.md) | Snapshot and lineage transitions |
| SQLite migration, indexing or incremental reuse | [bl-storage](../bl-storage/SKILL.md) | Restart, rollback and rebuild equivalence |
| BM25, fusion, ranking or missing citations | [bl-retrieval](../bl-retrieval/SKILL.md) | Ranked evidence and misses |
| Tree-sitter, imports, graph or impact analysis | [bl-structure](../bl-structure/SKILL.md) | Typed links and uncertainty |
| GGUF, llama.cpp or vector compatibility | [bl-embeddings](../bl-embeddings/SKILL.md) | Real inference or explicit degradation |
| Pending, approved, drifted or revoked lessons | [bl-memory](../bl-memory/SKILL.md) | Revision and visibility transitions |
| Applicability rules and hypothetical changes | [bl-contrast](../bl-contrast/SKILL.md) | Positive, negative and abstention cases |
| Receipt, retraction or continuation correctness | [bl-delta](../bl-delta/SKILL.md) | Reconstructed current packet |
| Check reports, attribution or semantic bindings | [bl-imports](../bl-imports/SKILL.md) | Snapshot-bound provenance |
| CLI UX, flags, JSON shape or packet limits | [bl-cli](../bl-cli/SKILL.md) | Exit code, channels, bytes |
| MCP schema, stdio lifecycle or cancellation | [bl-mcp](../bl-mcp/SKILL.md) | Two real clients |
| Use BranchLore to answer a repository question | [bl-consult](../bl-consult/SKILL.md) | Current citations and gaps |
| Agent ignores tools or cannot edit reliably | [bl-tool-fit](../bl-tool-fit/SKILL.md) | Attempt-to-success breakdown |
| Latency, memory, scaling or a claimed speedup | [bl-performance](../bl-performance/SKILL.md) | Paired timings and output equivalence |
| Design a private repair study | [bl-pilot](../bl-pilot/SKILL.md) | Frozen matched conditions |
| Count tokens, retries, tool calls or cache reuse | [bl-telemetry](../bl-telemetry/SKILL.md) | Reconciled host measurements |
| Independently assess anonymous repairs | [bl-blind-review](../bl-blind-review/SKILL.md) | Blind judgments, not condition labels |
| Score repair outcomes or interpret uncertainty | [bl-evaluation](../bl-evaluation/SKILL.md) | Denominators, intervals and decision |
| Develop a behavior test-first or characterize a refactor | [bl-tdd](../bl-tdd/SKILL.md) | Failing example or baseline, passing change and control |
| Select tests or verify an existing change | [bl-verify](../bl-verify/SKILL.md) | Behavior-level test evidence |
| Review an implementation before accepting it | [bl-review](../bl-review/SKILL.md) | Ranked observable defects |
| Choose documentation or write a walkthrough or runbook | [bl-docs](../bl-docs/SKILL.md) | Reproduced instructions and recovery |
| Draw UML classes, components or message sequences | [bl-uml](../bl-uml/SKILL.md) | Source-backed relationships and order |
| Map workflows, branches, swimlanes or data movement | [bl-flow](../bl-flow/SKILL.md) | Labeled paths and boundaries |
| Recover an implicit state machine or document a lifecycle | [bl-state-machine](../bl-state-machine/SKILL.md) | Transition table, guards and statechart |
| Document a schema, ER model or data lineage | [bl-data-docs](../bl-data-docs/SKILL.md) | Keys, dictionary and storage lifetime |
| Write CLI, MCP or JSON contract references | [bl-api-docs](../bl-api-docs/SKILL.md) | Request, response, errors and compatibility |
| Record an architecture decision or draft an RFC | [bl-adr](../bl-adr/SKILL.md) | Alternatives, status and consequences |
| Author GitHub guides, templates or release notes | [bl-github-docs](../bl-github-docs/SKILL.md) | Destination-specific Markdown or forms |
| Decide local readiness versus release | [bl-release](../bl-release/SKILL.md) | Scope-specific verdict and blockers |
| Quote a soft reminder without treating it as approval | [bl-soft-reminder](../bl-soft-reminder/SKILL.md) | Quoted guidance and interactive terminal |
| Prevent a skill-induced error from recurring | [bl-skill-evolution](../bl-skill-evolution/SKILL.md) | Causal step, corrected owner and replay |
| Add a workflow or maintain the catalog | [bl-skills](../bl-skills/SKILL.md) | Discovery, links and behavior checks |

## Compose sparingly

- **Bug:** reproduce, fix the first incorrect value and verify the behavior.
  Before closing, check which workflow decision contributed. If one did,
  apply the skill-evolution loop even when the bug is already fixed.
- **Feature:** state the contract and non-goal, select one owning discipline,
  prove a vertical slice, then document the observed interface.
- **Experiment:** separate adoption, correctness and cost. An agent that
  never received a successful result cannot establish retrieval quality.
  Keep solver, blind reviewer and condition-key roles separate.
- **Investigation:** trace the actual request and distinguish observed facts
  from inferred intent. Stop once the question is answered.

Report the result, strongest evidence, and any decision that remains open.
Do not load the whole catalog or perform all checks by default.
