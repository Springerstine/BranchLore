---
name: bl-retrieval
description: Tune or explain BranchLore lexical search, FTS5 BM25, dense ranking, reciprocal rank fusion, citation recall and ordering under byte budgets.
---

# Locate a lost citation

Apply the [boundaries](../branchlore/references/boundaries.md). Use
[development cases](../../../eval/development.json) for tuning. Name the
expected file, exact one-based line, bytes and a plausible distractor.

1. Trace query terms and file matches through [refresh](../../../src/core/refresh.cpp)
   to span selection in [context.cpp](../../../src/core/context.cpp).
   Identify whether the line was excluded, never ranked, demoted, or omitted
   by packing. More budget only diagnoses the last case.
2. Compare BM25 and default lexical with identical flags, then change a
   single factor. Check reported mode before attributing a win to vectors.
   `--retrieval` takes `hybrid`, `bm25`, `dense`, `graph` or `graph_spans`.
   `graph` clears `evidence` and leaves only links in `structure`;
   `graph_spans` keeps the lines those links name. Never score `graph` on
   returned lines. Whole definitions are ranked in `hybrid` only.
3. Compare exact source bytes, rank, omissions and negative-case noise.
   Preserve stable ordering on ties and visibly fail an impossible budget.
   A ranking change also needs a run with each report on (`--architecture`,
   `--changes`, `--graph`): they leave little room, and order decides what fits.

```sh
python3 tests/first_slice.py build/repomem Slice.test_01_cross_file_lookup Slice.test_budget_and_unknowns Slice.test_anchor_integrity
```

Use [frozen replay](../bl-evaluation/SKILL.md) after choosing the change,
not as a tuning loop. Report misses as well as hits; location recall is not
verified repair success.
