---
name: bl-data-docs
description: Write BranchLore database documentation, SQLite ER diagrams, data dictionaries, data lineage and migration notes. Distinguish enforced keys from application-level relationships.
---

# Document stored facts and their lifetime

Apply the [boundaries](../branchlore/references/boundaries.md) and
[diagram delivery checks](../bl-docs/SKILL.md#diagram-delivery). Trace
[migrations](../../../src/adapters/sqlite.cpp) in order, then inspect
[refresh](../../../src/core/refresh.cpp) and the reader and writer of each
selected relation. Use only synthetic data for example rows.

1. State the schema version and whether the diagram is physical or logical.
   Include primary and unique keys, conditional indexes, virtual tables
   and JSON payloads only where relevant. Never label an inferred join `FK`.
2. For each important field give storage type, semantic meaning, null or
   absent meaning, producer, consumer, scope, retention and invalidation.
   Separate actual SQLite constraints from validation performed by code.
3. Explain upgrade order, what survives rebuild versus purge, and refusal
   of unsupported newer schemas. Do not infer a downgrade path. Verify
   statements against an isolated database or name them as source-derived.

## Example: how is revision history represented?

This logical association follows [transition writes](../../../src/memory/decisions.cpp).
Each newly proposed revision receives a pending event. The DDL does not
enforce the relationship with a foreign key.

```mermaid
erDiagram
    decisions ||..|{ events : records
    decisions {
        TEXT id PK
        TEXT status
        TEXT lineage
    }
    events {
        TEXT id
        TEXT status
        TEXT snapshot
        INTEGER at
    }
```

| Field | Interpretation | Source of truth |
|---|---|---|
| `decisions.status` | Current revision status, not guaranteed visibility | Transition writer |
| `events.id` | Revision identifier repeated across status events, not an event key | Application convention |

Return the diagram, dictionary and evolution notes for the requested scope.
Use [state machines](../bl-state-machine/SKILL.md) for legal events rather
than encoding transition rules as relational constraints.
