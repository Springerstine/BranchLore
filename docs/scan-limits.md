# Scan limits

## `task_context` source cap

One `task_context` query reads at most 64 MiB of indexed source
(`task_context_source_cap`). Files are taken in path order. A file that does
not fit in the remaining bytes is skipped, and later files are skipped the
same way when they no longer fit.

When that cap stops the scan and later files are skipped, the packet reports:

- `gaps`: `["extraction_limit"]`
- `coverage.complete`: `false`
- `coverage.note`: a sentence that names the 64 MiB cap

The cap constant and ranking are unchanged. A query that stays under 64 MiB
does not add this gap.

## Rust and TypeScript outlines

Parsed outlines for `.rs`, `.ts`, `.tsx`, `.mts` and `.cts` use the same
`Outline` fields as the textual path. One file is parsed only up to 1 MiB,
65,536 facts, bounded parse memory, and 5 seconds of CPU. An oversized file,
a missing grammar, or a failed parse keeps the textual outline, leaves
`basis` as `textual`, and sets `gap`.
