# Completeness eval baseline

Frozen at BranchLore `main` `1d6210f5a3b2b34e9dfa3fa84d70162d03e1bfbe`.
Do not change queries, gold answers, fact checklists, command lists, or
MCP calls after the baseline is recorded.

## What this measures

Each task has a written gold answer and a fact checklist. An arm is
complete only when every checklist needle is present in the counted
payload. Completeness is `hits/total`. Tokens are every counted payload
needed to reach that stop, including follow-up reads.

This is a scripted retrieval baseline, not a live agent session.

## Tokenizer

Counts use **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.

## Arms

- **WITHOUT.** `rg` / `cat` / `ls` only. The frozen command list runs
  first. If the checklist is still incomplete, the harness cats
  `followup_files`.
- **WITH.** BranchLore MCP first, default 4096-byte budget. If the
  checklist is still incomplete, the harness cats files cited in the MCP
  text, then remaining `followup_files`, then the WITHOUT command list.

Handshake JSON is not counted. WITHOUT counts command lines plus stdout
plus stderr. WITH counts MCP `content[0].text` strings, then follow-up
transcripts.

## Repos

| Repo | URL | Commit | Language |
|---|---|---|---|
| BranchLore | https://github.com/Springerstine/BranchLore.git | `1d6210f5a3b2b34e9dfa3fa84d70162d03e1bfbe` | C++ |
| Meldilorn | https://github.com/Springerstine/Meldilorn.git | `e941569c9ef5b94dc9d877923fdf6281ef003739` | Rust |
| Perelandra | https://github.com/Springerstine/Perelandra.git | `817326e3ff67788870d2cabd6c0485dc481aab89` | Rust |
| ufo | https://github.com/unjs/ufo.git | `f06c800d0c59f2a4a1b9ba65eb6cb61a84419be6` | TypeScript |
| tomli | https://github.com/hukkin/tomli.git | `43a86ade8b795c6ef9b4ec53372a607cd1ed426f` | Python |

The original 12 tasks keep the queries and files from the 2026-12-29 KPI
measurement. ufo and tomli add the same four task kinds.

## Run

```sh
python3 eval/completeness.py --repos /path/to/checkouts --exe /opt/branchlore/bin/repomem
python3 -B tests/completeness.py
```

`--repos` must contain one checkout per suite repo name, each at the
pinned commit. Use a real clone, not a linked worktree: `repomem index`
refuses `unsupported_git_layout` when `.git` is a worktree file.

## Recorded baseline

Binary: `/opt/branchlore/bin/repomem`, SHA-256
`25a51f040b02bdc1670361517f5b47fa2a67b0f4b96291c1f590d703b7de9eca`,
baked from `375bf4e44b662b7644d4310c47b13ad0bf69fe93`, `lexical_only`.
Numbers are unrounded. Full rows are in
[completeness_baseline.json](completeness_baseline.json).

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k |
|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 187369 |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2608 |
| branchlore-impact | 6/6 | 29958 | 6/6 | 88123 |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121024 |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181582 |
| meldilorn-symbol | 4/5 | 10020 | 4/5 | 61355 |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 17668 |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114188 |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24936 |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2633 |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43728 |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74197 |
| ufo-orientation | 5/5 | 8925 | 5/5 | 30148 |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26982 |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106325 |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19271 |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3518 |
| tomli-impact | 5/5 | 8814 | 5/5 | 12195 |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21352 |

Miss: `meldilorn-symbol` is 4/5 on both arms. The frozen needle is
`apply_read takes a grant id`. The source line is
`` `apply_read` takes a grant id. `` with backticks. The checklist was
not changed after the run.