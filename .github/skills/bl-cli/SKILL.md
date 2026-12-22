---
name: bl-cli
description: Design BranchLore operator commands, CLI flags, help and errors, JSON response contracts, citation packing or serialized byte budgets.
---

# Test what crosses the process boundary

Apply the [boundaries](../branchlore/references/boundaries.md). Start at
[argument parsing](../../../src/cli/main.cpp), follow the shared
[request and packing code](../../../src/core/context.cpp), and consult
[limits](../../../src/core/project.hpp).

1. Define the user action, allowed operations, default, conflicting options
   and recovery message. Keep root, model, state and trust decisions under
   operator control. Ensure common request behavior agrees with MCP.
2. Capture stdout and stderr separately and check exit status. Distinguish
   malformed input from a valid expansion containing unavailable handles.
   Preserve usable evidence and per-handle errors for a mixed request.
3. Count the actual UTF-8 payload excluding the framing newline. Include
   multibyte text, escaped quotes, optional metadata, a digit change in
   omitted counts and a limit one byte below a fitting packet. Never slice
   JSON; refuse a budget that cannot fit the required response.

```sh
python3 tests/first_slice.py build/repomem Slice.test_budget_and_unknowns Slice.test_file_only
```

Return a reproducible command, exit code, channel, measured bytes and recovery
action. Update the corresponding [operator example](../../../README.md#read-evidence).
