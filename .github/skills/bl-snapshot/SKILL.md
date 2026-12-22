---
name: bl-snapshot
description: Diagnose BranchLore Git versus file-only identity, branch isolation, staging, dirty edits, history, generation rotation and stale handles.
---

# Track identity through change

Apply the [boundaries](../branchlore/references/boundaries.md). Trace
[Git identity](../../../src/adapters/git.cpp), [inventory](../../../src/core/snapshot.cpp),
[refresh](../../../src/core/refresh.cpp) and [observed facts](../../../src/memory/facts.cpp).

Use the test harness's temporary repository, never the user's branches.
Record source mode, project, lineage, snapshot, generation, and whether a
previously issued handle expands at each step.

- Start outside Git, then in a nested directory without its own `.git`.
  Parent history must not appear. Linked worktrees are not ordinary roots.
- Repeat with two commits, dirty content, staged content and branch switch.
  Same bytes do not imply the same Git scope. Current policy includes HEAD.
- Restore prior text. A matching content snapshot cannot revive an old
  capability. Separate same-lineage observations from bounded first-parent
  path history; neither establishes symbol identity.

```sh
python3 tests/first_slice.py build/repomem Slice.test_git Slice.test_file_only Slice.test_body_edit
python3 tests/memory.py build/repomem Memory.test_branch_and_rollback
```

Report the first unexpected identity change or reuse, not just the final diff.
