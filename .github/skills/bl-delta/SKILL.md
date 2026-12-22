---
name: bl-delta
description: Implement or debug BranchLore delta receipts, add/replace/retract/citation operations, expiration, continuation compatibility or stale guidance withdrawal.
---

# Reconstruct, then compare

Apply the [boundaries](../branchlore/references/boundaries.md). Use
[receipt implementation](../../../src/memory/delta.cpp) and the
[independent replay client](../../../tests/memory.py).

1. Keep the acknowledged full packet immutable. Change one input and repeat
   the same request with the prior receipt. Independently query current full
   state. A receipt is not a shortcut around current retrieval or review.
2. Replay operations in order on a deep copy. Respect array indices, merge
   citation fields, and install the new receipt last. A full response resets
   the client base. Compare all semantic fields, not just changed decisions.
3. Exercise no change, new evidence after an empty result, moved citations,
   supersession and revocation. Verify old advice cannot survive. Foreign,
   expired or policy-incompatible receipts require full fallback.

```sh
python3 tests/memory.py build/repomem Memory.test_delta Memory.test_delta_supersession Memory.test_delta_negative_dependencies_and_foreign_receipt
```

Report first mismatched field, operation and base condition. Only compare
compact bytes after equivalence; smaller JSON does not prove KV reuse.
