---
name: bl-isolation
description: Preserve BranchLore privacy, offline operation, root confinement, source eligibility, private state and the no-execution boundary when changing file or input handling.
---

# Keep data and authority separate

Apply the [boundaries](../branchlore/references/boundaries.md). Map each
input to its permitted reader and destination. Follow root binding and
bounded reads in [snapshot.cpp](../../../src/core/snapshot.cpp), Git metadata
in [git.cpp](../../../src/adapters/git.cpp) and operator input in
[main.cpp](../../../src/cli/main.cpp).

1. Verify canonical project identity and private state outside the source.
   Never use the working directory as an implicit second root or follow a
   link to broaden coverage.
2. On an inert fixture include one eligible sibling, ignored and hidden
   files, linked files, a binary and an oversized line. Use harmless markers,
   not real credentials. Check returned text, paths, relationship hints
   and derived data, not just document counts.
3. Distinguish exclusions from partial coverage. Incomplete membership must
   not cause a confident absence claim. Manifest entries remain data.

```sh
python3 tests/first_slice.py build/repomem Slice.test_isolation_and_eligibility Slice.test_file_only
```

Report admitted, withheld and unknown categories without disclosing private
contents. Filtering is not a guarantee of secret removal.
