---
name: bl-imports
description: Work on BranchLore ExecBridge check imports, provenance, partial coverage, per-test or call-edge traces, shared-line discount and external symbol bindings.
---

# Verify the observation, not the producer

Apply the [boundaries](../branchlore/references/boundaries.md). Use the
[import contracts](../../../README.md#imports-and-opt-in-experiments) and
[reports.cpp](../../../src/adapters/reports.cpp). Import only operator-supplied
local JSON outside the indexed root. No producer or project command runs.

1. Bind `project` and `snapshot` from the same current status. Validate
   path, line, bounds and granularity. Try a foreign ID and edit after
   import; neither may contribute current evidence.
2. For reports, distinguish aggregate from attributed test locations and
   ordered call edges. Partial or inconclusive is not passed. Compare traces
   off/on and check shared infrastructure does not dominate specific evidence.
   An overlapping failure can flag conflict, not revoke human intent.
3. For bindings, match both call and definition against current parsed
   facts. Preserve ambiguity if the producer or target is unavailable.

```sh
python3 tests/memory.py build/repomem Memory.test_import Memory.test_trace_granularity Memory.test_bound_external_resolution
```

Return accepted scope, observed completeness, attribution limits and exactly
what was withheld. Never equate a declared script with its result.
