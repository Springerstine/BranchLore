---
name: bl-verify
description: Select and run BranchLore behavior tests, add a failing regression first, or verify a product change across process restarts and optional configurations.
---

# Prove the requested behavior

Apply the [boundaries](../branchlore/references/boundaries.md). Work at the
observable interface. State expected output and a case that should not change.
For a bug demonstrate the failure with a disposable input before editing.
Use the existing process harnesses and rebuild changed native code first.

| Behavior | CTest name | What to inspect beyond exit status |
|---|---|---|
| [Lookup and lifecycle](../../../tests/first_slice.py) | `first_slice` | Exact line bytes, restart, stale refusal, model skip |
| [Decisions and increments](../../../tests/memory.py) | `memory` | Immutable history, branch separation, full replay |
| [Impact and syntax](../../../tests/structure.py) | `structure` | Parsed coverage versus fallback, uncertainty |
| [Scoring](../../../tests/evaluation.py) | `evaluation` | Undefined costs, paired intervals, unmatched inputs |
| [Second protocol client](../../../tests/client.mjs) | `node_client` | Registered when Node is present, real stdin/stdout |

Use `ctest --test-dir build -C Release -R '^memory$' --no-tests=error --output-on-failure`
with the selected name. For a single case use the owning skill's Python
selector. Run the full matrix only for shared contracts or a requested sweep:

```sh
ctest --test-dir build -C Release -N
ctest --test-dir build -C Release --no-tests=error --output-on-failure -V
```

Compare the failing and corrected outputs, including negative cases. Report
commands, registered versus executed suites, conditional skips and untested
risks. Do not call a unit test an independent repair verification.
