---
name: bl-state-machine
description: Discover and document explicit or implicit BranchLore state machines, lifecycle diagrams, statecharts, transition tables, event guards, forbidden transitions and recovery across restarts.
---

# Recover the machine before drawing it

Apply the [boundaries](../branchlore/references/boundaries.md) and
[diagram delivery checks](../bl-docs/SKILL.md#diagram-delivery).
Choose one identity and time scale: a revision, connection, request,
receipt or handle. Do not mix an object's lifecycle with a user's session.

1. Find initializers, persisted fields, event writers, early returns,
   status queries, time comparisons and teardown. Include rollback, restart
   and missing records. Start with the [decision code](../../../src/memory/decisions.cpp)
   or [MCP connection](../../../src/mcp/server.cpp), not just enum names.
2. For implicit states, write predicates over observable facts. Two situations
   need separate states when the same next event permits different behavior.
   For a receipt, existence alone is insufficient: expiry and request policy
   also matter. Label derived names as analyst terminology. Keep independent
   dimensions separate rather than enumerating impossible combinations.
3. Build a table **before** the graph. For each edge identify who can cause
   it, the guard, persisted effect, returned outcome and source or test.
   Distinguish no-op, refusal, transition and destruction. Record unknown
   transitions as unknown, not impossible.
4. Draw reachable transitions only. A terminal status is not deletion.
   Verify an ordinary path, a forbidden event, and a restart or expiry case
   against [behavior tests](../../../tests/memory.py). Flag untested edges.

## Example: what happens to one decision revision?

The status is persisted. Visibility is a separate predicate: an approved
revision may be out of scope, or withheld without a status change.

| From | Actor / event | Guard | Result and effect |
|---|---|---|---|
| pending | Human approves | Current lineage, complete inventory, valid fingerprints and proposal, confirmation | approved; event recorded |
| pending | Human attempts approval | Anchor fingerprint mismatch | `proposal_changed`; stays pending |
| approved | Context evaluates drift | Defining anchor changed, memory enabled, matching lineage | needs_review on publication; advice withheld |
| approved | Context evaluates lineage | Branch or HEAD commit differs; anchors unchanged | Report needs_review for this snapshot; stored status stays approved; advice withheld; switching back restores the approval |
| needs_review | Human approves same revision | Not pending | `invalid_transition`; no approval |

```mermaid
stateDiagram-v2
    [*] --> pending : valid proposal
    pending --> approved : human approves current revision
    pending --> rejected : human rejects
    approved --> needs_review : drift detected
    approved --> revoked : human revokes
    needs_review --> revoked : human revokes
    approved --> superseded : replacement approved
    needs_review --> superseded : replacement approved
```

The table illustrates selected guards, not the full audit log. Supersession
changes **two** revisions atomically; the replacement has its own lifecycle.
For a requested full specification expand the table to every edge, including
the absence of an automatic return from `needs_review` to `approved`.
