---
name: bl-flow
description: Draw BranchLore Mermaid flowcharts, activity diagrams, data-flow diagrams, swimlanes, decision trees and architecture maps from real execution paths or data movement.
---

# Trace one process or data path

Apply the [boundaries](../branchlore/references/boundaries.md) and
[diagram delivery checks](../bl-docs/SKILL.md#diagram-delivery). Pick one
trigger and define the observable end conditions before drawing.

- **Control flow:** use actions for nodes and predicates for decisions.
  Label the branches, loop exit, early refusal, retry limit and recovery
  where implemented. A retry arrow is a claim about actual behavior.
- **Data flow:** label arrows with the data carried, not sequence numbers.
  Distinguish reads from writes, derived caches from durable decisions and
  operator input from agent input. Do not imply that source code is run.
- **Swimlanes or architecture map:** group nodes by actor, module or trust
  boundary with `subgraph`. Choose one grouping dimension. For message
  ordering use [sequences](../bl-uml/SKILL.md); for persistent history use
  [states](../bl-state-machine/SKILL.md).

## Example: can a completed answer be published?

The [publication check](../../../src/core/context.cpp) rescans before
commit. This view starts after answer construction and omits transport
delivery and other errors.

```mermaid
flowchart TD
    A["Answer prepared"] --> B["Scan root again"]
    B --> C{"Same snapshot as initial scan?"}
    C -->|No| D["Refuse with snapshot_changed"]
    C -->|Yes| E["Commit transaction"]
    E -->|Success| F["Return packet"]
```

Walk a stable request and a concurrent edit through the diagram. List
excluded branches in the caption. If an edit is possible but unobserved,
label it as a source-derived path, not an observed race.
