---
name: bl-native
description: Implement or refactor BranchLore C++20 code involving RAII, SQLite and native adapter ownership, JSON conversions, worker lifetimes or shutdown.
---

# Protect native lifetimes

Apply the [boundaries](../branchlore/references/boundaries.md). Start with
the owning type in [project.hpp](../../../src/core/project.hpp) or
[sqlite.hpp](../../../src/adapters/sqlite.hpp), then identify every borrowed
view that crosses the proposed change.

- A selected `Span*` depends on the owning index. Check vector reallocation,
  object moves and lifetime through serialization. Copy views that must
  outlive a SQLite statement step, JSON value, request or source buffer.
- Pair native acquisition with release on early return, exception, rollback
  and teardown. Keep model context, weights and backend order explicit.
  Surface native failure; use the model degradation path only for model errors.
- Validate Boost.JSON types before narrowing or accessing fields. A lookup
  must not mutate absent arguments. Exercise wrong types and boundary lengths.
- For worker changes trace request ownership, output serialization, cancellation
  and EOF joining in [server.cpp](../../../src/mcp/server.cpp). Keep blocking
  inference outside protocol-reader critical sections.

Build with existing warnings, then test the affected error path and a second
request in the same process. For lifetime changes use a separate supported
sanitizer build if available. Report the lifetime invariant and actual checks.
