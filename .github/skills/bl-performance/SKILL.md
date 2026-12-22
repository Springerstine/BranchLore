---
name: bl-performance
description: Profile BranchLore indexing, warm queries, memory use, SQLite contention, native inference or transport overhead and validate a proposed optimization.
---

# Measure equivalent work

Apply the [boundaries](../branchlore/references/boundaries.md). Write the
claim with operation, input size, percentile, cache state and quality guard.
Read [the replay timer](../../../eval/compare.py) before citing it: aggregate
subprocess time is not isolated ranking latency.

1. Use matched Release builds and identical local data. Record file, span
   and byte counts, storage location, CPU/device, flags and actual mode.
   Separate first index, unchanged refresh, one-file edit, CLI process
   startup and repeated requests in a single MCP session.
2. Alternate baseline and change. Record sample count, warmups, failures,
   median, tail when sufficiently sampled, and peak memory if relevant.
   Profile separately to locate scan, parsing, SQLite, vector search,
   packing or transport work before choosing one optimization.
3. Compare line identity, order, omissions, errors and stale refusal on the
   same inputs. Reject apparent wins caused by less coverage, skipped work,
   model fallback or a changed budget. `changed_files` is not a timer.

Report raw denominators, bottleneck evidence, uncertainty and any quality
tradeoff. Send model-cost or cache claims to [bl-telemetry](../bl-telemetry/SKILL.md).
