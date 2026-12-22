---
name: bl-architecture
description: Explain BranchLore internals or design a cross-module feature, refactor, evidence type, storage contract or compatibility change.
---

# Trace one contract

Apply the [boundaries](../branchlore/references/boundaries.md). Pick a real
request and follow [CLI](../../../src/cli/main.cpp) or [MCP](../../../src/mcp/server.cpp)
to [shared dispatch](../../../src/core/context.cpp). Identify which parts
actually run for that operation; do not assume every request ranks spans.

1. Sketch producer -> typed value -> persisted identity -> invalidation ->
   consumer. Start from [Project, Inventory, Span and Index](../../../src/core/project.hpp).
   Mark where paths become trusted, who owns each value and when it expires.
2. For each new field specify its authority, absent meaning, size bound,
   scope, compatibility and withdrawal condition. Trace both packet packing
   and receipt projections. Keep transport validation separate from common policy.
3. Compare extending one existing type with introducing a new boundary.
   Prefer the smaller change unless it would conflate observation and intent.
4. When implementing, use [test-driven development](../bl-tdd/SKILL.md)
   for the first observable contract change. For a pure refactor, first
   capture a passing baseline for a representative packet and failure response.
   Before normalizing variable IDs, test what each ID still permits. For
   source handles, expand while current, edit and restore the original text,
   then require `stale_handle` for the old handle even if the snapshot matches.
   Compare packet content separately after restart.

**Reject the refactor if an old handle expands after a generation change.**
Matching text or snapshot never overrides this failure. Only a newly issued
handle may succeed for the restored generation.

For identity changes, run the [transition tests](../../../tests/first_slice.py):

```sh
python3 tests/first_slice.py build/repomem Slice.test_file_only Slice.test_git
```

Return the flow, affected call sites, one rejected alternative and a precise
invariant to test. For a historical "why", distinguish documented rationale
from an inference about what the code permits.

When the requested output is documentation, turn the trace into the
[appropriate view](../bl-docs/SKILL.md#select-the-smallest-useful-deliverable).
Use [state machines](../bl-state-machine/SKILL.md) for rules spread across
flags, persistence and guards, even when there is no explicit state enum.
