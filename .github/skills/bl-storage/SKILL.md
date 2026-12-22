---
name: bl-storage
description: Change BranchLore SQLite schemas, FTS5 persistence, transactions, incremental refresh, temporal facts or cache invalidation without losing reviewed memory.
---

# Prove incremental and clean state agree

Apply the [boundaries](../branchlore/references/boundaries.md). Map affected
tables in [sqlite.cpp](../../../src/adapters/sqlite.cpp) to their writers in
[refresh.cpp](../../../src/core/refresh.cpp) and [facts.cpp](../../../src/memory/facts.cpp).
Separate durable decisions and reports from derived rows and expiring receipts.

1. For each changed cache list dependencies besides text: path, eligibility,
   parser policy, vector compatibility, resolution candidates and lineage.
   Include the case where a previously missing file appears.
2. Verify addition, deletion, rename, same-length edit and no-op. Compare
   incremental results against fresh state for the same final source.
   Compare semantic content and ordering; test opaque identities separately.
3. Fail an update before publication. Reopen and check that no mixed generation
   is visible. An unknown newer schema must fail without rewriting it. For a
   migration also exercise a populated predecessor and a second reopen.

```sh
python3 tests/memory.py build/repomem Memory.test_incremental_equivalence Memory.test_branch_and_rollback
python3 tests/first_slice.py build/repomem Slice.test_newer_schema Slice.test_anchor_integrity
```

State which migration and rollback cases actually ran. Never reset a live
database to make a failing test pass.
