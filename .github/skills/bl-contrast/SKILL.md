---
name: bl-contrast
description: Refine BranchLore opt-in contrast predicates, paired examples, ledger membership, hypothetical renames, guard invalidation or conflicting advice.
---

# Test both action and abstention

Apply the [boundaries](../branchlore/references/boundaries.md). Follow
[guard evaluation](../../../src/memory/contrast.cpp) and the
[registry proposal](../../../eval/registry-proposal.json). Check labels
and origin; synthetic cases are not observed operator outcomes.

1. Use a disposable registry. Compare ordinary approved behavior with
   contrast enabled on clean membership, body-only edit, rename and ledger
   reconciliation. Preserve the ordinary path when the switch is off.
2. Simulate `entries/beta.txt` to `entries/gamma.txt` without writing it.
   Expect missing `gamma`, stale `beta` and a hypothetical label. Confirm
   the real source and next ordinary query are unchanged.
3. Distinguish a predicate that is false from one that cannot be evaluated.
   Test filtered members, missing ledger, changed checker and conflicting
   applicable actions. Do not resolve a conflict by arbitrary ranking.

```sh
python3 tests/memory.py build/repomem Memory.test_contrast Memory.test_disputed_contrasts Memory.test_withhold_incomplete_set
```

Report the paired inputs, expected action, actual action or abstention
reason, and which dependency invalidated cached results.
