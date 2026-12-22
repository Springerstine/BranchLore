---
name: bl-debug
description: Reproduce and isolate a BranchLore bug, hang, stale response, intermittent failure or CLI versus MCP discrepancy before changing code.
---

# Find the first incorrect transition

Apply the [boundaries](../branchlore/references/boundaries.md). Capture the
symptom, expected observable and smallest synthetic input. Hold build,
request, flags, bytes and starting state fixed. Do not start by clearing state.

1. Compare fresh versus reused state, then same process versus restart.
   For a stale citation use original -> edit -> restore. Distinguish
   snapshot equality from generation and handle validity.
2. Compare the CLI packet with decoded MCP content, not the entire envelope.
   If both fail, follow scan, refresh, selection, policy, packing and final
   verification in [context.cpp](../../../src/core/context.cpp). Otherwise
   inspect framing, argument conversion and client-side truncation first.
3. For a hang set a bounded timeout. Separate waiting for stdin, database
   writer lock, model initialization and worker completion. Preserve stderr;
   never insert diagnostics into protocol stdout.
4. State one competing explanation and run a control that rules it out.
   Add the smallest failing behavior test to the [existing suite](../bl-verify/SKILL.md)
   before fixing the responsible layer. Rerun that case and the control.
5. Check whether the workflow caused or missed the first divergence. If so,
   [correct its owner](../bl-skill-evolution/SKILL.md) before closing the fix.
   Skip this handoff if already investigating for that workflow.

Return **repro -> first divergence -> cause -> proof**. If not reproduced,
report the exact missing observation rather than a speculative fix.
