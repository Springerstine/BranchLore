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

`--strict-cheaper` is an optional release gate. Default runs stay
unchanged. The gate exits non-zero unless every task is 100% complete
and WITH tokens are strictly below WITHOUT tokens. The gate also fails
when the counted task total is 0. `results.json` keys each task entry
by `id` and records `suite_task_count`.

## Tokenizer

Counts use **gpt-tokenizer 4.1.2 `o200k_base`**. This is **not Grok's tokenizer**.
The counter refuses any other package version or encoding, records the loaded
version in the results JSON, and counts identical bytes twice to confirm the
same total. The install is pinned by `eval/tokenizer/package.json` and
`eval/tokenizer/package-lock.json`, including the package integrity hash.
The counter loads only `GPT_TOKENIZER_PATH` and fails if that path is missing
or does not match the lockfile.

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
python3 eval/completeness.py --repos /path/to/checkouts --exe build/repomem --install-tokenizer
python3 -B tests/completeness.py
```

The default harness path is offline. It counts tokens only when
`--tokenizer` or `GPT_TOKENIZER_PATH` already points at a lockfile install.
If that directory is absent, the token-count step is skipped with a clear
message. `--install-tokenizer` copies the committed lockfile into a private
`mktemp -d` directory (mode 0700) and runs `npm ci --ignore-scripts`, adding
`--offline` when an npm cache is present. The private directory is removed
on exit, including after an error. `--tokenizer` may point at an existing
install only when that install matches the lockfile version.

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
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3025 |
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

`meldilorn-symbol` was re-recorded after Zachary corrected the
`grant_id` needle to `` `apply_read` takes a grant id. ``. Both arms
are now 5/5. Other tasks were not re-run.

## Call-graph re-run

Binary: `build/repomem` from this branch, SHA-256
`1b6aeab2f30310438a846da8b130dc6c48fd6b7f49706ab77ad5f2c553393c2f`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table above is unchanged.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 9/20
tasks, up from 5/20 on the baseline. Impact tasks except `ufo-impact` now
finish inside the 4096-byte MCP packet, so follow-up cats do not run.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Baseline WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 187357 | 187369 | yes |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2599 | 2608 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1010 | 88123 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121050 | 121024 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181646 | 181582 | yes |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3027 | 3025 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 890 | 17668 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114178 | 114188 | yes |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24949 | 24936 | yes |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2607 | 2633 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1148 | 43728 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74237 | 74197 | yes |
| ufo-orientation | 5/5 | 8925 | 5/5 | 30161 | 30148 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26998 | 26982 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106334 | 106325 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19249 | 19271 | yes |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3500 | 3518 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 1076 | 12195 | no |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21342 | 21352 | yes |

WITH still costs more than WITHOUT on the 11 tasks whose MCP packets miss
checklist needles, so the harness cats cited files and `followup_files`.
Orientation and entrypoint needles such as `repomem`, `no_std`, toolchain
pins, and `add_executable(repomem` are not call-graph facts. `ufo-symbol`
and `ufo-impact` miss `src/parse.ts` because that file is excluded as a
secret (`assigned_secret` at line 137), so the frozen outline and impact
calls return `blocked_path`.

## Fix-round re-run

Binary: `build/repomem` from this branch after the review fixes, SHA-256
`ac6b68415b3f85492ac04f2a7494ab2035c952f09da857c7f9658c4ea37d7deb`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier call-graph re-run above are unchanged.
Raw rows are in [completeness_fix1_results.json](completeness_fix1_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 6/20
tasks, down from 9/20 on the first call-graph re-run. Budget trim now drops
new graph text, signature, and mentions before existing callers and callees.
On `branchlore-impact`, `perelandra-impact`, and `tomli-impact` the 4096-byte
MCP packet no longer holds those needles, so the harness cats cited files.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 176610 | 187357 | yes |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2614 | 2599 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 88136 | 1010 | yes |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121052 | 121050 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181636 | 181646 | yes |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 1830 | 3027 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 1005 | 890 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114199 | 114178 | yes |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24967 | 24949 | yes |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2687 | 2607 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43743 | 1148 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74236 | 74237 | yes |
| ufo-orientation | 5/5 | 8925 | 5/5 | 24113 | 30161 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26994 | 26998 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106337 | 106334 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19273 | 19249 | yes |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3505 | 3500 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12202 | 1076 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21363 | 21342 | yes |

## Fix-round 2 re-run

Binary: `build/repomem` from this branch after fix round 2, SHA-256
`95aca91dad62e5251838badf4694a9e1687214ed3edb560bb79410c945eaa151`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows are in [completeness_fix2_results.json](completeness_fix2_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 6/20
tasks, the same count as the fix-round re-run. Budget trim now keeps
signature and direct call text longer. `branchlore-impact` WITH tokens fell
from 88136 to 57348 and `perelandra-impact` from 43743 to 34316, but those
4096-byte MCP packets still miss checklist needles, so the harness cats
cited files. `tomli-impact` is still 12200 WITH tokens, above WITHOUT 8814.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 176610 | 176610 | yes |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2625 | 2614 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 57348 | 88136 | yes |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121037 | 121052 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181601 | 181636 | yes |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 1830 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 1005 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114193 | 114199 | yes |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24953 | 24967 | yes |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2664 | 2687 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 34316 | 43743 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74225 | 74236 | yes |
| ufo-orientation | 5/5 | 8925 | 5/5 | 24113 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26996 | 26994 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106333 | 106337 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19271 | 19273 | yes |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3505 | 3505 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12200 | 12202 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21335 | 21363 | yes |

## Fix-round 3 re-run

Binary: `build/repomem` from this branch after fix round 3, SHA-256
`ffe656c5463ae9dc4feec1ee96b2644b536edd5dd7c5de2414d9ea26acec5099`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows are in [completeness_fix3_results.json](completeness_fix3_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 6/20
tasks, the same count as the fix-round 2 re-run. `branchlore-impact` WITH
tokens rose from 57348 to 60434 and `perelandra-impact` from 34316 to 54377.
Those 4096-byte MCP packets still miss checklist needles, so the harness
cats cited files. `tomli-impact` is 12217 WITH tokens, above WITHOUT 8814.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 176610 | 176610 | yes |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2614 | 2625 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 60434 | 57348 | yes |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121041 | 121037 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181629 | 181601 | yes |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 1830 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114201 | 114193 | yes |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24958 | 24953 | yes |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2670 | 2664 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 54377 | 34316 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74220 | 74225 | yes |
| ufo-orientation | 5/5 | 8925 | 5/5 | 24113 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26994 | 26996 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106325 | 106333 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19279 | 19271 | yes |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3502 | 3505 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12217 | 12200 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21348 | 21335 | yes |

## Fix-round 4 re-run

Binary: `build/repomem` from this branch after fix round 4, SHA-256
`6fc812fae22e1ebb0cf48cdd1bd7442ed30bac6e36cc84f8b464cf3b6bce0472`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows are in [completeness_fix4_results.json](completeness_fix4_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 7/20
tasks, up from 6/20 on the fix-round 3 re-run. Direct call text now stays
after confidence is dropped. `branchlore-impact` WITH tokens fell from 60434
to 1095 and the 4096-byte packet holds the checklist, so follow-up cats do
not run. `perelandra-impact` fell from 54377 to 43750 but still misses
needles, so the harness cats cited files. `tomli-impact` is 12214 WITH
tokens, above WITHOUT 8814.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 176610 | 176610 | yes |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2626 | 2614 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1095 | 60434 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 121042 | 121041 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 181643 | 181629 | yes |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 1830 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 114202 | 114201 | yes |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 24953 | 24958 | yes |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2683 | 2670 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43750 | 54377 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 74232 | 74220 | yes |
| ufo-orientation | 5/5 | 8925 | 5/5 | 24113 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26998 | 26994 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106340 | 106325 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 19268 | 19279 | yes |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3490 | 3502 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12214 | 12217 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21360 | 21348 | yes |

## Retrieval and continuation re-run

Binary: `build/repomem` from this branch, SHA-256
`6759db157e10e6f00f60a56081f52209214b898cf0bbb8655dd463e43e35c79a`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows from that re-run were later replaced by [completeness_prC_results.json](completeness_prC_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 13/20
tasks, up from 7/20 on the fix-round 4 re-run. Mixed queries now return
architecture plus README module and crate names. Entry-point queries include
indexed config and entry files. `more` continues omitted items.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2214 | 176610 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2616 | 2626 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1095 | 1095 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 86372 | 121042 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2241 | 181643 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3041 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2317 | 114202 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2362 | 24953 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2686 | 2683 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43750 | 43750 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2585 | 74232 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 25310 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27009 | 26998 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106760 | 106340 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2395 | 19268 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3513 | 3490 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12214 | 12214 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21418 | 21360 | yes |

WITH still costs more than WITHOUT on 7 tasks. Quoted checklist needles such
as `op->name == "mcp"`, `"name": "ufo"`, and `name = "tomli"` cannot match
inside JSON MCP text, so those packets stay incomplete and the harness cats
every cited path. Compact `search` is unchanged and still cites many of those
paths on entry-point tasks. `ufo-orientation` still misses `parse.ts` because
that file is excluded as a secret, and the frozen architecture packet cites
`CHANGELOG.md`. `ufo-symbol` and `ufo-impact` still hit `blocked_path` on
`src/parse.ts`. `perelandra-impact` still misses `uart::init`, `gdt::init`,
and `xsave::init` inside the 4096-byte impact packet. `tomli-impact` still
misses `return loads(s, parse_float=parse_float)`. Call-graph trim order is
unchanged. `meldilorn-symbol` WITH tokens rose from 1830 to 3041 and remain
below WITHOUT 5101. `ufo-orientation` WITH tokens rose from 24113 to 25310.

## PR C routing re-run (historical)

Binary: `build/repomem` from this branch, SHA-256
`c008013c5f399ef43b7f580e96f33ccdffefa4b632acee1fdc3e80c8cbdc22c7`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows are in [completeness_prC_results.json](completeness_prC_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 13/20
tasks. Orientation queries return `query_kind` `orientation`. Entry files
rank query-named paths and `fn main` / MCP handler lines first. A cut packet
sets `complete` false.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2234 | 176610 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2615 | 2626 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1095 | 1095 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 86356 | 121042 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2138 | 181643 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3035 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2336 | 114202 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2394 | 24953 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2692 | 2683 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43750 | 43750 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2590 | 74232 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 25273 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 26995 | 26998 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 7255 | 7255 | yes |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 106730 | 106340 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2162 | 19268 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3506 | 3490 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12214 | 12214 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21375 | 21360 | yes |

WITH still costs more than WITHOUT on 7 tasks. Quoted checklist needles such
as `op->name == "mcp"`, `"name": "ufo"`, and `name = "tomli"` cannot match
inside JSON MCP text, so those packets stay incomplete and the harness cats
every cited path. Compact `search` is unchanged and still cites many of those
paths on entry-point tasks. `ufo-orientation` still misses `parse.ts` because
that file is excluded as a secret, and the frozen architecture packet cites
`CHANGELOG.md`. `ufo-symbol` and `ufo-impact` still hit `blocked_path` on
`src/parse.ts`. `perelandra-impact` still misses `uart::init`, `gdt::init`,
and `xsave::init` inside the 4096-byte impact packet. `tomli-impact` still
misses `return loads(s, parse_float=parse_float)`. Call-graph trim order is
unchanged. `meldilorn-symbol` WITH tokens rose from 1830 to 3035 and remain
below WITHOUT 5101. `ufo-orientation` WITH tokens rose from 24113 to 25273.

## JavaScript regex scanner re-run (historical)

Binary: `build/repomem` from this branch, SHA-256
`d7f7f45127b16642a45ae8053d5c9bca4d8f6f740b2a5e472dca5eaeab3aa481`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table and the earlier re-runs above are unchanged.
Raw rows are in [completeness_prC_results.json](completeness_prC_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 13/20
tasks. The JavaScript scanner now reads regex literals, including quotes
inside the regex. ufo `src/parse.ts` indexes. Quoted password assignments
still exclude, and a file that stays unsure still fail-closes.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior WITH o200k | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2234 | 176610 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2615 | 2626 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1095 | 1095 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 86356 | 121042 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2138 | 181643 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3035 | 1830 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 959 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2336 | 114202 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2394 | 24953 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2692 | 2683 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 43750 | 43750 | yes |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2590 | 74232 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 29255 | 24113 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27562 | 26998 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1010 | 7255 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 108355 | 106340 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2162 | 19268 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3506 | 3490 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12214 | 12214 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 21375 | 21360 | yes |

WITH still costs more than WITHOUT on 7 tasks. Quoted checklist needles such
as `op->name == "mcp"`, `"name": "ufo"`, and `name = "tomli"` cannot match
inside JSON MCP text, so those packets stay incomplete and the harness cats
every cited path. Compact `search` is unchanged and still cites many of those
paths on entry-point tasks. `ufo-orientation` now lists `src/parse.ts`, and
the frozen architecture packet still cites `CHANGELOG.md`. Follow-up cats
`CHANGELOG.md` and `src/parse.ts`. `ufo-symbol` can outline `src/parse.ts`,
but the quoted signature still cannot match JSON, so follow-up cats
`src/parse.ts` and `CHANGELOG.md`. `ufo-impact` now holds the checklist in
the 4096-byte packet. `perelandra-impact` still misses `uart::init`,
`gdt::init`, and `xsave::init` inside the 4096-byte impact packet.
`tomli-impact` still misses `return loads(s, parse_float=parse_float)`.
Call-graph trim order is unchanged.

## PR C fix round 4

Binary: `build/repomem` from this branch, SHA-256
`c29ad39510b9fd26322f5f44c9263db8f1361397de74319ea08cfd2aea2c57d6`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, MCP calls, and grader are unchanged.
The tables above are historical.
Raw rows are in [completeness_prC_fix4_results.json](completeness_prC_fix4_results.json).
Default MCP calls leave `plain_text` off, so the harness and the default reply
measure the same JSON packet.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Compact search for an entry-word query ranks lockfiles, changelogs, and
tests lower and cites at most 6 files the query does not name. Named files
still appear. Some entry-point WITH costs fell after fewer cited files were
followed up.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior fix3 WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2155 | 2159 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2518 | 2515 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1070 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | 120407 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2180 | 2185 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2895 | 2901 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 983 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | 2533 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2429 | 2429 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2753 | 2698 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1171 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | 2296 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26097 | 26106 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27582 | 27591 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1039 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | 107781 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2330 | 2329 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3558 | 3547 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12220 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14648 | 20391 | yes |

WITH still costs more than WITHOUT on 6 tasks. Quoted checklist needles are a
harness limit: `grade()` searches the raw MCP JSON string, so a quote inside a
source line is stored as `\"` and cannot match a needle such as
`op->name == "mcp"`, `"name": "ufo"`, `name = "tomli"`, or
`export * from "./parse"`. The later MCP text item is opt-in, and the frozen
harness still reads only `content[0]`. The frozen suite is unchanged.
Call-graph trim order is unchanged.

## PR C fix round 3 (historical)

Binary: `build/repomem` from this branch, SHA-256
`6e3c6425e71c6496294fdbd5b6cd1d87f92551e3ce59b840c22c78345d7c4c86`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, MCP calls, and grader are unchanged.
The tables above are historical.
Raw rows are in [completeness_prC_fix3_results.json](completeness_prC_fix3_results.json).
Default MCP calls leave `plain_text` off, so the harness and the default reply
measure the same JSON packet.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Search no longer drops files an entry-point query names, so some
entry-point WITH costs rose after follow-up cats of cited files.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior fix2 WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2159 | 2157 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2515 | 2525 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1070 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 120407 | 14068 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2185 | 2185 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2901 | 2883 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 983 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2533 | 2434 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2429 | 2429 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2698 | 2732 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1171 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2296 | 1968 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26106 | 26114 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27591 | 27599 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1039 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 107781 | 1540 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2329 | 2324 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3547 | 3555 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12220 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 20391 | 6446 | yes |

WITH still costs more than WITHOUT on 6 tasks. Quoted checklist needles are a
harness limit: `grade()` searches the raw MCP JSON string, so a quote inside a
source line is stored as `\"` and cannot match a needle such as
`op->name == "mcp"`, `"name": "ufo"`, `name = "tomli"`, or
`export * from "./parse"`. The later MCP text item is opt-in, and the frozen
harness still reads only `content[0]`. The frozen suite is unchanged.
Call-graph trim order is unchanged.

## PR C fix round 2 (historical)

Binary: `build/repomem` from this branch, SHA-256
`8d567be6382a59e02dfe88ce7f16f9c1e0e8995ce967e385fe77474b9a01f025`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, MCP calls, and grader are unchanged.
The tables above are historical.
Raw rows are in [completeness_prC_fix2_results.json](completeness_prC_fix2_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Entry-point packets now answer with ranked config and entry files.
Compact search for an entry-point query cites those files.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior fix1 WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2157 | 2118 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2525 | 2626 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1041 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 14068 | 90991 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2185 | 1978 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2883 | 3038 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 983 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2434 | 2352 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2429 | 2400 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2732 | 2682 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1153 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 1968 | 2604 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26114 | 27978 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27599 | 27544 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1022 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 1540 | 108005 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2324 | 2297 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3555 | 3520 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12220 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 6446 | 23569 | yes |

WITH still costs more than WITHOUT on 6 tasks. Quoted checklist needles are a
harness limit: `grade()` searches the raw MCP JSON string, so a quote inside a
source line is stored as `\"` and cannot match a needle such as
`op->name == "mcp"`, `"name": "ufo"`, `name = "tomli"`, or
`export * from "./parse"`. A later MCP text item can carry the unescaped line
for an agent, and the frozen harness still reads only `content[0]`. The frozen
suite is unchanged. `ufo-entrypoint` WITHOUT is 538 tokens. WITH is 1540 and
still needs follow-up because the quoted needles miss. `tomli-impact` MCP text
now includes `return loads(s, parse_float=parse_float)` and still misses
`tests/test_misc.py`. Call-graph trim order is unchanged.

## PR C fix round 1 (historical)

Binary: `build/repomem` from this branch, SHA-256
`80282898482fbef62f9fdd1766a20b249ddc2ad0e4edebd49ed34999d2c9cb27`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The tables above are historical.
Raw rows are in [completeness_prC_fix1_results.json](completeness_prC_fix1_results.json).

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Benchmark-specific ranking rules are gone. `perelandra-impact` now
holds `uart::init`, `gdt::init`, and `xsave::init` in the 4096-byte packet.

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | Prior prC WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2118 | 2234 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2626 | 2615 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1041 | 1095 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 90991 | 86356 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 1978 | 2138 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 3038 | 3035 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 959 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2352 | 2336 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2400 | 2394 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2682 | 2692 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1153 | 43750 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2604 | 2590 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 27978 | 29255 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27544 | 27562 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1022 | 1010 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 108005 | 108355 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2297 | 2162 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3520 | 3506 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12214 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 23569 | 21375 | yes |

WITH still costs more than WITHOUT on 6 tasks. Quoted checklist needles are a
harness limit: `grade()` searches the raw MCP JSON string, so a quote inside a
source line is stored as `\"` and cannot match a needle such as
`op->name == "mcp"`, `"name": "ufo"`, `name = "tomli"`, or
`export * from "./parse"`. An unescaped text field would still be JSON-escaped
in that string. The frozen suite is unchanged. Follow-up then cats every cited
path. `tomli-impact` MCP text still misses `tests/test_misc.py`. Compact
`search` still cites extra paths on the entry-point tasks that need follow-up.
Call-graph trim order is unchanged.

## Tokenizer pin re-run

Binary: `build/repomem` from this branch, SHA-256
`d8364ff3f0e91a644b0202f48313e096410d6a204b5b0060e783c8a82e55557c`.
The WITH arm used this binary, not `/opt/branchlore/bin/repomem`.
Tokens are **gpt-tokenizer 4.1.2 `o200k_base`**. This is **not Grok's tokenizer**.
The frozen suite, gold, needles, command lists, and MCP calls are unchanged.
The baseline table above is unchanged.

PR E installed `gpt-tokenizer@2.1.2`. That package has no
`esm/encoding/o200k_base` module, so the old counter fell back to the package
default `encode()`, which is `cl100k_base`. The results JSON still copied the
suite label `o200k_base`. All 20 WITHOUT payloads kept the same bytes as fix4
and prE; prE WITHOUT counts match `cl100k_base` of those bytes, and this re-run
matches the fix4 `o200k_base` counts.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Two back-to-back runs counted identical payload bytes to the same
totals. Some WITH payloads changed only in snapshot handles, and three WITHOUT
`rg` payloads changed line order, so those arms can report different token
counts for different bytes.

Raw rows are in [completeness_prF_results.json](completeness_prF_results.json)
and [completeness_prF_rerun.json](completeness_prF_rerun.json).

### Payload hashes for the two prF runs

The saved payloads from those two runs were hashed with SHA-256. 27 of 40
payloads were identical. These 13 differed:

| Payload | prF run 1 SHA-256 | prF run 2 SHA-256 |
|---|---|---|
| branchlore-impact-WITHOUT.txt | `207aa2cb344d19d89880dda88bc46631d9de5680d57b02e9b2e4436433d9f72f` | `781df332a95bc6ee455dde2665501522a37036f97007c3cfaa665db507fc212e` |
| branchlore-orientation-WITH.txt | `ad78aa3537d47ea2eb47ac91f2daefde6a827e805270c0b39d530c5f337108c9` | `e81e4522574a54c63184bb26446dcced562a0fa3a28344970bb6713edc09e83a` |
| branchlore-symbol-WITH.txt | `2e933add6d1c74d96e63520337039946c95a1eb079f7b05582dc12b6fb235cff` | `04a0af83f65cd7ac56c92682561a37cd8fe63bebb7a69e0707c272dfff51991a` |
| meldilorn-orientation-WITH.txt | `6ba137cf5f4db18ca060a8f4fe340ff25ed29ebf1b9494dcce8845e0ec2ec019` | `1e7a238827186ef4280db35f031cbba589a14fbe1959dade17b30444ad3eee80` |
| meldilorn-symbol-WITH.txt | `d58cf5d3d74e0659c8f87256ca9198c0e54a58ff91dcef316547e790b3da998c` | `6cc403cb46e0efa5c76f4d96863666e4122232bddb8702c3442a908d26b163ba` |
| perelandra-orientation-WITH.txt | `c6407a2702975edb373407544bc7f7b1a2fb5a8a1aa625ab2b307ee99f383459` | `2775c16f5546d2dfa16c248dc461d9b01a261b7d2d4eda46e3efafabeb2dff05` |
| perelandra-symbol-WITH.txt | `63e0c588475c831d5d50cb580cb7ef70ab3919d79370a66fb8a3db0c1412318c` | `9443165e4edb85a5241a2a5939e28713d17f712b4745b3330941e16789f939b6` |
| tomli-orientation-WITH.txt | `50559ef3ed5b5df85ee74c98041eabab0fd0a1d9de45db61847e161ee231294b` | `81a1ed96a17dddd66b4fbbf49e2578997673022a3ad5c9abd1b58920f7a15970` |
| tomli-symbol-WITH.txt | `4e95177778706f40f4ed85680a440c9bc9295ddc2496d6dbbb8be4afcfe5cc98` | `d172d5c1eecb1b144b2daaae10d4e263d44643cbf110524916ec18caa03c8106` |
| ufo-impact-WITHOUT.txt | `38496058e0281db29cc14d5a76c0aed2f93572b7e6c47271a12bc3a805907b98` | `52e6723a296cce55c419112471b398cd890e85864c330a1f84cfc88c15c2d80b` |
| ufo-orientation-WITH.txt | `5bc02ac0f1e9dfa5860a1668fecf22f89cd0b37b310df44d481cf3daa7b49f69` | `a613421abeea281a9a07afcfaa916d384bdbe8d458e070b2dcd87bc5a132ac95` |
| ufo-symbol-WITH.txt | `31aab54c54d1ca4ecedece923f26c73a86180a0ab8dfc4760d8457db61f4de30` | `4534908a6a45b67f60f5e2e516dcce734e61b6fb5fedeb62e4f5e15c4d672f0c` |
| ufo-symbol-WITHOUT.txt | `4e827be458a28c25062d2322d0a2210dc7fff141e06d1031e36b73e2b96d8abd` | `cc5201350c1128fcd38085fd3998121a2a9cd3e33571694c24b3502a763cde03` |

The WITHOUT diffs are `rg` line-order changes. The WITH diffs are snapshot
handles. Later eval JSON rows store `payload_sha256` for each arm.

### PR E WITHOUT counts are cl100k_base

The saved prF WITHOUT payloads have the same bytes as the PR E WITHOUT
payloads. Those bytes were counted once with `cl100k_base` from the pinned
gpt-tokenizer 4.1.2 install. All 20 PR E WITHOUT totals match that recount.

| Task | WITHOUT bytes | PR E WITHOUT | cl100k_base |
|---|---|---|---|
| branchlore-orientation | 100197 | 25429 | 25429 |
| branchlore-symbol | 52765 | 12956 | 12956 |
| branchlore-impact | 121002 | 29845 | 29845 |
| branchlore-entrypoint | 29580 | 7782 | 7782 |
| meldilorn-orientation | 14115 | 4439 | 4439 |
| meldilorn-symbol | 20992 | 5122 | 5122 |
| meldilorn-impact | 60452 | 15668 | 15668 |
| meldilorn-entrypoint | 48680 | 11366 | 11366 |
| perelandra-orientation | 9443 | 3527 | 3527 |
| perelandra-symbol | 11518 | 3320 | 3320 |
| perelandra-impact | 45496 | 12765 | 12765 |
| perelandra-entrypoint | 24165 | 7831 | 7831 |
| ufo-orientation | 30544 | 8970 | 8970 |
| ufo-symbol | 11182 | 2945 | 2945 |
| ufo-impact | 29134 | 7662 | 7662 |
| ufo-entrypoint | 1571 | 539 | 539 |
| tomli-orientation | 31900 | 8911 | 8911 |
| tomli-symbol | 27218 | 6902 | 6902 |
| tomli-impact | 34896 | 8738 | 8738 |
| tomli-entrypoint | 14950 | 4000 | 4000 |

First run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | prE WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2160 | 2114 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2518 | 2479 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1066 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | 42115 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2185 | 2194 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2894 | 2902 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 993 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | 2513 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2432 | 2409 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2754 | 2693 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1193 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | 2239 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26103 | 26093 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27588 | 27494 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1050 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | 83872 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2324 | 2304 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3563 | 3483 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12109 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | 14456 | yes |

Second run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | prE WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2160 | 2114 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2513 | 2479 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1066 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | 42115 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2187 | 2194 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2891 | 2902 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 993 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | 2513 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2430 | 2409 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2716 | 2693 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1193 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | 2239 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26107 | 26093 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27576 | 27494 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1050 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | 83872 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2324 | 2304 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3544 | 3483 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12109 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | 14456 | yes |

## PR 29 fix round 1

Binary: `build/repomem` from this branch, SHA-256
`388eef632d7712613ce323097fce6595f3eb83dd05f4cc765a2385d8ee1bf773`.
The WITH arm used this binary. Tokens are **gpt-tokenizer 4.1.2 `o200k_base`**.
This is **not Grok's tokenizer**. The frozen suite, gold, needles, command
lists, and MCP calls are unchanged. Each arm now stores `payload_sha256`.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. 26 of 40 payload hashes matched across the two back-to-back runs.
These 14 differed:

| Payload | fix1 run 1 SHA-256 | fix1 run 2 SHA-256 |
|---|---|---|
| branchlore-orientation-WITH | `e617164365b04e0b7eab7fd4a97f64725b6d9b23b12747fc7b30d341eaa74cc8` | `1a684489eabb42131ec59ae0853189678571da0469d915125b33c7b0bfb0b96c` |
| branchlore-symbol-WITH | `2b1dd276df242143d000535716d5fde5bf47b097627850e1ece3d0c12115cbed` | `b9670d6ffa3097c4cf1995ffa4cfdabafc17699dc3482d4d3f029ca202c38f9d` |
| branchlore-impact-WITHOUT | `2d349c802f9e983511ac026e07df4d00eab3cf364764e87fac28c84f02c720fe` | `edc8a6b994ec67138e1c5121da391088fc70d96bd8681aee0d3f5f3b0580f987` |
| meldilorn-orientation-WITH | `6e8b05dff1aff63f500b713b31004f1afd5bb96f188c4e3bfb857d551224a6c2` | `826994c891e550cc6370fa2d9abbf33a3936e4b91e714b17814b27daa769eb7b` |
| meldilorn-symbol-WITH | `ecadfe2a55575a5c05efd882c5d3ecd0fe91f0decc98481c27563523ce783945` | `5eb36d5f7de313ce31479fc29900aeff6dfac69e27c9581c826b2697809930df` |
| perelandra-orientation-WITH | `4dc28ce1646ab427b715aefe106aa109ff4384a92f7d33f976a7014a7ce14bd7` | `4721bbc1fc40747db96e4591b752b001a9605b1798d6beab55d1355124900b8b` |
| perelandra-symbol-WITHOUT | `43301276a346fd0d9188b9d47c7fd8e9a5906980e1627c754d932bcc1ead981a` | `336ee6b596e6ce3a7b75b0909bde08b3003fe6a5ae4d96d48817e63c0a2801ea` |
| perelandra-symbol-WITH | `3d42738740f31fb08c07f0e3bb11e9cb96b5b56ec4fdf36295b402d7f735dd12` | `4bfb0766ecff40e01bbf115d664c35ecccc3f5b155be7cc121920aa09206e15f` |
| perelandra-impact-WITHOUT | `d8ba65a917034e7bd7b7a141d0ebb1c08bef59cf64fad83b4dd87c1ddd561fa4` | `e8bb467e217384257be72b4ec4120a9cb6987fa4d65f12e3f6d3a48c342a9fa0` |
| ufo-orientation-WITH | `a6da30ee8db24c0575c52131adbda12a2edb128ade401cb11ff46e89de91f5a4` | `2e9fa399931ad820b1d71e941911e08025b806d2bba55abb2510c02d2eb4a39c` |
| ufo-symbol-WITH | `00b207381573082c4a68456aee6204f7707347ff6930f8aabcae25d5af7f86c5` | `acf3fd9767b68868fa1cd701791c0d930e27f4bd0da0fedcf4de6e3d36f6d611` |
| ufo-impact-WITHOUT | `38496058e0281db29cc14d5a76c0aed2f93572b7e6c47271a12bc3a805907b98` | `52e6723a296cce55c419112471b398cd890e85864c330a1f84cfc88c15c2d80b` |
| tomli-orientation-WITH | `0bf2c6912ec0c39ed8cba863b4e70b113ecc3b69f2bc2ccbe8e822944c69517d` | `8f0ef954f1b3f0efdc7488d5fb81e53204c7b8f6ff86d3df0659e32b86ae668d` |
| tomli-symbol-WITH | `be65efcd467b4726efa2c6773eb9b345346ac1fb2e3819fb5473048121b2425b` | `f201474fcedf5d4833d3ef5887671a550a885636a78694dfd02c82af14bb6f27` |

Raw rows are in [completeness_prF_fix1_results.json](completeness_prF_fix1_results.json)
and [completeness_prF_fix1_rerun.json](completeness_prF_fix1_rerun.json).

First run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | prE WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2155 | 2114 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2522 | 2479 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1066 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | 42115 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2180 | 2194 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2900 | 2902 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 993 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | 2513 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2427 | 2409 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2722 | 2693 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1193 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | 2239 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26098 | 26093 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27590 | 27494 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1050 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | 83872 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2323 | 2304 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3552 | 3483 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12109 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | 14456 | yes |

Second run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | prE WITH | WITH follow-up |
|---|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2158 | 2114 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2518 | 2479 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | 1066 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | 42115 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2181 | 2194 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2894 | 2902 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | 993 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | 2513 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2425 | 2409 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2725 | 2693 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | 1193 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | 2239 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26111 | 26093 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27596 | 27494 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | 1050 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | 83872 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2326 | 2304 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3560 | 3483 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | 12109 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | 14456 | yes |

## PR G

Binary: `build/repomem` from this branch, SHA-256
`a86810ea4f585fa07da36db2dc856a376bfc2fd54c6bca02447dbf15b31504cd`.
The WITH arm used this binary. Both runs installed the lockfile tokenizer
with `--install-tokenizer`. Tokens are **gpt-tokenizer 4.1.2 `o200k_base`**.
This is **not Grok's tokenizer**. The frozen suite, gold, needles, command
lists, and MCP calls are unchanged. Each arm stores `payload_sha256`.

WITH is complete 20/20. WITH uses fewer o200k tokens than WITHOUT on 14/20
tasks. Token counts matched on 31 of 40 payloads. These 9 WITH counts differed:

| Payload | prG run 1 o200k | prG run 2 o200k |
|---|---|---|
| branchlore-orientation-WITH | 2155 | 2152 |
| branchlore-symbol-WITH | 2513 | 2523 |
| meldilorn-orientation-WITH | 2182 | 2183 |
| meldilorn-symbol-WITH | 2888 | 2886 |
| perelandra-orientation-WITH | 2427 | 2428 |
| perelandra-symbol-WITH | 2695 | 2741 |
| ufo-orientation-WITH | 26106 | 26099 |
| ufo-symbol-WITH | 27586 | 27579 |
| tomli-symbol-WITH | 3565 | 3548 |

26 of 40 payload hashes matched across the two back-to-back runs.
These 14 differed:

| Payload | prG run 1 SHA-256 | prG run 2 SHA-256 |
|---|---|---|
| branchlore-orientation-WITH | `a507cdd95644406ede3dd233f8504605bfbe4d778bceb4195c118721efe68151` | `53e000a38ccbad574d707192d01c77b4dab0001b3dd4a8ca72a512a8a18e8a18` |
| branchlore-symbol-WITH | `30e7c1af1b7756be2dcf568d963b2e5136e8d5bb577344542fd074aab0eb86d7` | `bb918920f83b678b8320dfa5aa758096cecaa89cae5d5ee5143cadd9477e5b43` |
| branchlore-impact-WITHOUT | `987a536ecf526f259dc2bc7992945a434163857ce80ffe516de4721822e436f6` | `d160703f080a707a1c9c89c4c4b339f428fd76d8dc73465db6d71f46171c02d9` |
| meldilorn-orientation-WITH | `1c85cd2dd94f6916dd4f99b4c4c21d59981a3dd7356ceeb13f3aef3468c153dc` | `d0c3bd7fa21c2ef86f3b33b506f11e5070a21831bc94e87df2b02ad7f55e7e34` |
| meldilorn-symbol-WITHOUT | `bec6ab806759d2f683d443891cd8528c485d96720dcfae30b83371c2ace07c4b` | `ac516e3b3794ad25b054c00d542f86dff9d71d58afee8095167364df5efb0e22` |
| meldilorn-symbol-WITH | `92be452143b2da5472992bf8e96d32502b802ee8e65e26eba2aacca337bce6fc` | `6ebc469a7ecb66f7588fe9b39e02e272c7bd82c5dee7041e5932ccc543ce6529` |
| meldilorn-impact-WITHOUT | `56db74f69646283436d87d527eb3a2d7dd79eb8f34ad2e436038e4f485252260` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| perelandra-orientation-WITH | `780e234931ed3677d8811f30fc5028e6b9d4c007e0a1305de2c49e0ce7bacdeb` | `4501d2423cf90757499266706bbd9932bae0de98d4297bd3fc9da2603c5efcf0` |
| perelandra-symbol-WITH | `9c1c40b4fbbc40dbf676169f4258fa4a483b6579458b22f8af46b88910caf967` | `9c3768f1afb50ab9fce658d581ecece6f6894a75392ac3df9144091bdb482c9b` |
| perelandra-impact-WITHOUT | `9d107044a8d839d335403e40ee29044368546312df4496e6cc2a72d53f979842` | `da72e3404da128a187402bb798bcc9e04cba68677a01c21369a313858a9e2c24` |
| ufo-orientation-WITH | `ea699908fbb3e9c3d1becfaf70fa6a4432b97fdcd0a2288d01bf44a291ca61d2` | `45469966b7347b5042ae8829d72fe66d05c366f79d4689da68d20bdb4691cc08` |
| ufo-symbol-WITH | `5f88e414c4002d037a9d81729ce864fcd00bf3a5364d5a4cac6c746e2f3b5d42` | `58049c477d3575c430c032a77f64c5a4990270241381f01bfbd7c20352c1c471` |
| tomli-orientation-WITH | `eca4799fcb7f482d614164f35323fa54df8024b6d56c62a84ce5935173ce76b5` | `8f6a2067417182a3d6664ead5fb00fc79b3d1df162501fc2314c5878bfbe299e` |
| tomli-symbol-WITH | `ab49a919e5c83512fcbb295e3d2d31896802158ed243458b6fc61110c6c52b62` | `36477a229faa447ab7645c52c1297bf3a4698304f957354bb5091b99096a5114` |

Raw rows are in [completeness_prG_results.json](completeness_prG_results.json)
and [completeness_prG_rerun.json](completeness_prG_rerun.json).

First run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | WITH follow-up |
|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2155 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2513 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2182 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2888 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2427 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2695 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26106 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27586 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2328 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3565 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | yes |

Second run:

| Task | WITHOUT | WITHOUT o200k | WITH | WITH o200k | WITH follow-up |
|---|---|---|---|---|---|
| branchlore-orientation | 5/5 | 25570 | 5/5 | 2152 | no |
| branchlore-symbol | 5/5 | 12989 | 5/5 | 2523 | no |
| branchlore-impact | 6/6 | 29958 | 6/6 | 1070 | no |
| branchlore-entrypoint | 6/6 | 7906 | 6/6 | 42594 | yes |
| meldilorn-orientation | 5/5 | 4410 | 5/5 | 2183 | no |
| meldilorn-symbol | 5/5 | 5101 | 5/5 | 2886 | no |
| meldilorn-impact | 5/5 | 15692 | 5/5 | 983 | no |
| meldilorn-entrypoint | 5/5 | 11325 | 5/5 | 2464 | no |
| perelandra-orientation | 5/5 | 3542 | 5/5 | 2428 | no |
| perelandra-symbol | 4/4 | 3327 | 4/4 | 2741 | no |
| perelandra-impact | 6/6 | 12827 | 6/6 | 1171 | no |
| perelandra-entrypoint | 6/6 | 7875 | 6/6 | 2276 | no |
| ufo-orientation | 5/5 | 8925 | 5/5 | 26099 | yes |
| ufo-symbol | 4/4 | 2953 | 4/4 | 27579 | yes |
| ufo-impact | 5/5 | 7676 | 5/5 | 1039 | no |
| ufo-entrypoint | 5/5 | 538 | 5/5 | 82516 | yes |
| tomli-orientation | 5/5 | 8905 | 5/5 | 2328 | no |
| tomli-symbol | 4/4 | 6964 | 4/4 | 3548 | no |
| tomli-impact | 5/5 | 8814 | 5/5 | 12220 | yes |
| tomli-entrypoint | 4/4 | 3997 | 4/4 | 14552 | yes |

## PR H

Root causes below are mechanisms, not task names. They were confirmed on
`main` `5e643f9b6b028c4077d9ad4fa21c0f4c3831611a` with BranchLore
`task_context`, `architecture`, `search`, `outline`, and `impact`, then
checked in source.

WITH tokens rise when a 4096-byte MCP packet omits a checklist fact, or
when the fact is present only as a JSON-escaped string. The harness then
cats every path-like string in that packet. The MCP answers themselves
stay a few kilobytes. Follow-up reads dominate the counted payload.

1. **Budget spent on diagnostics before structure.** `trim_architecture`
   cuts each subsystem `files` and `symbols` list to 4 before it cuts
   `documentation`, `constraints`, or `violations`. A live architecture
   packet on this repository kept four files per large subsystem and still
   listed dozens of violation rows. Orientation then loses source file
   names that a file list would have answered.

2. **Overview lists collect path-shaped noise.** `collect_modules` treats
   any slash-separated README or manifest token as a module when it ends
   with `/` or looks like a crate name. Tokens that start with `/` or
   contain `//` are URL fragments, not directories. They occupy the
   module cap and hide real names.

3. **Entry rows keep a main-centered window and a short entry-file set.**
   Non-config entry rows choose a 12-line window around `int main` /
   `fn main`. Command-dispatch lines far above `main` fall outside that
   window. `install*.sh` and setup scripts named by a manifest are not
   entry files, so those paths never enter the entry packet.

4. **Hidden folders stay unindexed.** Any path component that starts with
   `.` is blocked. Tool config under a hidden folder is invisible. Dev
   Security has not agreed to list hidden folders, so this PR does not
   change that rule. Secret scanning stays.

5. **Symbol answers omit re-export and importer files.** `attach_related`
   adds importers only when the caller asks. A barrel file that
   re-exports the defining module is not listed on a default identifier
   query, so the public export path is missing.

6. **Impact omits related tests unless asked, and ranks weak callers with
   certain ones.** Related tests attach only when `include` contains
   `tests`. Callers keep walk order, so `unknown_receiver` name matches
   can appear before certain callers. A test path that does not contain
   the symbol name is then absent from the default packet.

7. **Over-budget lists drop rows from the tail.** `fill` and `drop_tail`
   keep full definition bodies until a row no longer fits, then drop the
   rest. Paths of later matches disappear even when a `path:line` row
   would still fit. The `more` handle can continue, but the first packet
   no longer names every match.

8. **Compact search repeats the path on every row.** MCP `search` uses
   compact `lines`, each `[path, line, text]`. The same path is written
   once per hit. Grouped CLI search already writes a path once; the
   default search tool does not.

9. **Search cites documentation lines that only list file names.** A
   README or other doc line that enumerates generated or lock files can
   match an entry query and become a cited path. Follow-up then reads
   those files even when a manifest line already holds the package fact.

10. **The completeness grader matches raw MCP JSON.** `grade()` searches
    the serialized packet. A quote inside a source line is stored as
    `\"`, so a needle that contains `"` cannot match even when the fact
    is present. The follow-up rule then cats cited files. Zachary decided
    on 2026-12-29 to parse JSON before matching. Needles, gold answers,
    the task list, command lists, MCP calls, and the follow-up rule stay
    frozen. JSON escaping and MCP content order stay unchanged.

H4 (hidden tool config) is skipped in this PR.

## PR H grader

The completeness grader now decodes JSON string values before matching
needles, and still matches the raw text. Non-JSON text is matched raw.
Both arms use the same grader. The reason is cause 10: a quote inside a
source line is stored as `\"` in the MCP packet, so a raw substring
match misses a fact that is present and the follow-up rule then reads
cited files. Needles, gold answers, the task list, command lists, MCP
calls, JSON escaping, and MCP content order are unchanged. `--grader raw`
keeps the old substring match so the grader change can be measured alone.
The current raw grader now decodes JSON string values before it matches
needles (`eval/completeness.py:84`).
The grader change landed in commit
`2f8c17bc33d743e1aa567f933893b9e54847205d`.

## PR H pre-review

Existing-test edits from this PR. Assertions that still hold were restored.
Where the output shape changed on purpose, the replacement checks the new
shape at equal or greater strength.

| Old assertion | Why it changed | New assertion | File:line |
|---|---|---|---|
| `prefix_of(violations)` "violations are trimmed from the end" | `trim_architecture` now counts violations by kind before it cuts other lists. Detail rows are no longer a prefix of the original list. | Counted rows keep `kind` and `count`, have no `path`, and the counts sum to the original total. | `tests/arch_report.cpp:166` |
| `violations_omitted == dropped tail` | Counted trim omits every detail row, so the omitted count is the original total. | `violations_omitted` equals the original violation count. | `tests/arch_report.cpp:180` |
| Loop over `("documentation","constraints","violations","subsystems")` requiring each kept list to be a prefix | Documentation, constraints, and subsystems still trim from the end. Violations are counted. | The prefix loop stays for documentation, constraints, and subsystems. Violations must be counted rows whose counts sum to the full list, with `violations_omitted` equal to that full length. | `tests/arch_report.py:135` |
| `assertTrue(search["lines"])` | Default MCP search now returns grouped `rows`, not compact `lines`. | `assertTrue(search["rows"])` | `tests/cloud_mcp.py:60` |
| `assertTrue(cut.get("definitions_omitted") or cut.get("more"))` and `assertIs(cut.get("complete"), False)` | These still hold at 4096 bytes: head keeps 24 of 40 definitions, `definitions_omitted=16`, `complete=false`. | Restored unchanged. | `tests/task_context.py:154` |
| Budgets `1340` / `1348` | H7 shortened the packet, so those budgets no longer sit on the drop-all / keep-one boundary. The omitted-count invariant is unchanged. | Same invariant at `680` / `690`: dropped packet has 0 callers and `callers_omitted=5`; the next packet keeps `c0.py` call line 4, omitted 4, and `more`. | `tests/task_context.py:606` |
| `assertTrue(all("hop" in row for row in kept_rows))` | The first kept caller at 690 is a walk row. Walk rows never carried `hop`, including on base at a wider budget. Graph caller rows still carry `hop`. | The graph-only caller `c2.py` call line 5, kept at 4096 bytes, must include `hop`. | `tests/task_context.py:619` |

### Isolation

Base src `5e643f9b6b028c4077d9ad4fa21c0f4c3831611a` was built in a separate
worktree. The counted eval used this branch's `eval/completeness.py` grader.
Tokenizer: gpt-tokenizer 4.1.2 `o200k_base`, `--install-tokenizer`. Base src
was not committed.

JSON grader on base src, two runs: WITH 141812 and 141771, WITHOUT 189294,
complete 20/20, cheaper 15/20.

Raw grader on base src, two runs: WITH 235354 and 235340, WITHOUT 189294,
complete 20/20, cheaper 14/20.

Grader-only effect, base JSON vs base raw: 141812 vs 235354, a drop of 93542.
The JSON grader recovers facts whose quotes are escaped. Base JSON still
follows up on `branchlore-entrypoint`, `ufo-orientation`, `ufo-symbol`, and
`tomli-impact`, because those packets still omit a checklist fact.

Program effect at the pre-review head, head JSON vs base JSON: 80608 vs 141812, a drop of 61204.
Head JSON follows up only on `branchlore-entrypoint`. The review-fix remeasure is below.

Base JSON run 1 per-task WITH:

| Task | WITH | Follow-up |
|---|---:|---|
| branchlore-orientation | 2158 | no |
| branchlore-symbol | 2519 | no |
| branchlore-impact | 1070 | no |
| branchlore-entrypoint | 42594 | yes |
| meldilorn-orientation | 2186 | no |
| meldilorn-symbol | 2895 | no |
| meldilorn-impact | 983 | no |
| meldilorn-entrypoint | 2464 | no |
| perelandra-orientation | 2430 | no |
| perelandra-symbol | 2731 | no |
| perelandra-impact | 1171 | no |
| perelandra-entrypoint | 2276 | no |
| ufo-orientation | 26105 | yes |
| ufo-symbol | 27575 | yes |
| ufo-impact | 1039 | no |
| ufo-entrypoint | 1847 | no |
| tomli-orientation | 2329 | no |
| tomli-symbol | 3563 | no |
| tomli-impact | 12220 | yes |
| tomli-entrypoint | 1657 | no |

Base JSON run 2 per-task WITH:

| Task | WITH | Follow-up |
|---|---:|---|
| branchlore-orientation | 2155 | no |
| branchlore-symbol | 2523 | no |
| branchlore-impact | 1070 | no |
| branchlore-entrypoint | 42594 | yes |
| meldilorn-orientation | 2179 | no |
| meldilorn-symbol | 2894 | no |
| meldilorn-impact | 983 | no |
| meldilorn-entrypoint | 2464 | no |
| perelandra-orientation | 2433 | no |
| perelandra-symbol | 2689 | no |
| perelandra-impact | 1171 | no |
| perelandra-entrypoint | 2276 | no |
| ufo-orientation | 26109 | yes |
| ufo-symbol | 27594 | yes |
| ufo-impact | 1039 | no |
| ufo-entrypoint | 1847 | no |
| tomli-orientation | 2329 | no |
| tomli-symbol | 3545 | no |
| tomli-impact | 12220 | yes |
| tomli-entrypoint | 1657 | no |

### Raw-grader WITH rise

PR G raw WITH was 235330. Pre-review head raw WITH was 304661. The rise was 69331.
The review-fix remeasure is below.
Base src with this branch's raw grader is 235354, so the rise is the
program change, not a grader change. Output was not changed to satisfy
the raw grader.

Three tasks grew raw follow-up. The rest of the rise is those three
tasks, partly offset by tasks that stopped following up or cited fewer
files.

`ufo-orientation` rose from 26106 to 108243. Head architecture now lists
every subsystem file, so the MCP text has 36 unique path-like strings
and 28 existing cited files, against 17 and 8 on PR G. Head MCP now
contains `query.ts`. The package fact `"name": "ufo"` is present only
as the escaped JSON string `\"name\": \"ufo\"`, so the raw grader still
misses it and cats every cited file, including `package.json`,
`pnpm-lock.yaml`, and the test files. JSON grading decodes that string
and this task stays at 2372 with no follow-up. On PR G the same raw
miss also happened, but the cited set was the trimmed file lists, so
follow-up was cheaper. After the cited cats, PR G still missed
`query.ts` and ran the WITHOUT commands, which is why that older
payload cats `README.md` and `package.json` a second time.

`branchlore-entrypoint` rose from 42594 to 44271. Head now keeps
`op->name == "mcp"` inside an escaped JSON excerpt, so JSON grading
finds it and raw grading does not. `.cursor/mcp.json` is still
unlisted. Follow-up still cats the cited files, and head also cites
`templates/cloud-environment/install-branchlore.sh`, so the cited read
is one file longer.

`tomli-entrypoint` rose from 14552 to 14639. The facts `name = "tomli"`
and `__all__ = ("loads", "load", "TOMLDecodeError")` still render only
inside escaped JSON excerpts. Raw matching still follows up. Head also
cites `setup.py`, so that follow-up reads one extra file.

`ufo-symbol` still follows up under the raw grader because the
`parseURL` signature keeps quotes that JSON-escape. Head WITH fell from
27586 to 26926 because the shorter packet cites fewer paths.
`ufo-entrypoint` still misses the escaped package name and re-export
line; WITH fell from 82516 to 82369. `tomli-impact` fell from 12220 to
1111 because `tests/test_misc.py` is now in the MCP packet, so raw
matching no longer follows up.

No remaining raw miss on these tasks came from a shorter unsigned
form. The misses that still trigger follow-up are quoted needles stored
with `\"` inside JSON strings. JSON grading still sees those facts, so
the counted JSON suite does not pay this raw follow-up cost.

## PR H review fix

Head src changed, so the counted JSON-grader eval was re-run twice, the raw
grader twice, and the held-out MarkupSafe suite once. Tokenizer:
gpt-tokenizer 4.1.2 `o200k_base`, `--install-tokenizer`. Each committed
result file stores tokenizer identity and `payload_sha256` per arm.

JSON-aware grader, two runs: WITH 80821 and 80829, WITHOUT 189294.
All 20 tasks complete. WITH is cheaper on 18/20. The only follow-up is
`branchlore-entrypoint`.

Raw grader, two runs: WITH 304877 and 304865, WITHOUT 189294. All 20
tasks complete after follow-up. WITH is cheaper on 15/20.

Held-out MarkupSafe, JSON grader: head WITH 9305, WITHOUT 17440, complete
4/4. Base WITH stays 15308. Head entrypoint is 1014 and does not follow up.

Isolation base JSON is unchanged: WITH 141812 and 141771. Program effect,
review-fix head JSON vs base JSON: 80821 vs 141812, a drop of 60991.

Result files:

- [completeness_prH_json_results.json](completeness_prH_json_results.json)
- [completeness_prH_json_rerun.json](completeness_prH_json_rerun.json)
- [completeness_prH_raw_results.json](completeness_prH_raw_results.json)
- [completeness_prH_raw_rerun.json](completeness_prH_raw_rerun.json)
- [completeness_prH_iso_json_results.json](completeness_prH_iso_json_results.json)
- [completeness_prH_iso_json_rerun.json](completeness_prH_iso_json_rerun.json)
- [completeness_prH_held_results.json](completeness_prH_held_results.json)
- [completeness_prH_held_base_results.json](completeness_prH_held_base_results.json)

### JSON-aware run 1

WITH 80821, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2173 | 25570 | 5/5 | False | 7925 | `739f2eb79258350a8b69251fc8eca36fa24c8012d463d746b9fa5736f6e124d4` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2609 | 12989 | 5/5 | False | 9150 | `4cc63b4d25393e6c3a6654fa465dc01ef10cd68310b08308e6c490a337d4d8ed` | `a8507e832dfa9e4e3ab0563ffca42fcfd00550322e77657eb3dfa85d77a7c2aa` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `b5d2b8adb270cde822b888c4a796b4e30d6895ad12307f238c1a831a407e24f5` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2478 | 4410 | 5/5 | False | 7816 | `d8c394c22961f5e829fee4026211a787bc60a72280115c9e2fe12fc449efa1ba` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2592 | 5101 | 5/5 | False | 9651 | `cc5bb929e60ec1e0036e115dd538c066d59f6493b038e01d468dc9090d8dec3e` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2410 | 3542 | 5/5 | False | 7815 | `f5f5837b2b57c4a267d23a0eef5c0834550805851d336c8e247d10077b06178a` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2557 | 3327 | 4/4 | False | 8462 | `b520dec7d255c1a37233c4af46f5786a0a8d597ad559ce816a9d00001850ece9` | `347af3c366b0818deb026a85070fd9dd1ba6fd13e22063220a1066b1decd02c1` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `25eac0fb172bc311f63fef7eff788e5d0b1d0c58228e0bb3bf47aee73d80605a` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2372 | 8925 | 5/5 | False | 7848 | `999c31cf6be33b1a6f529ca00b2a432636c353c54209bc8614c6fad064510517` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2403 | 2953 | 4/4 | False | 7851 | `b008b6693021915b07ec5f1d683e3dac8f7c4046e55d02f6f484911cdcbf4ba3` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1609 | 8905 | 5/5 | False | 5286 | `5be35c720f522aea3481243992238f851c6896be1d35fd85d14204cc3f9808fb` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2251 | 6964 | 4/4 | False | 7997 | `c13c41c0f68b191f0e3e3fdd8bdd6a029400845643a1f7bad63d42df9826863a` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### JSON-aware run 2

WITH 80829, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2176 | 25570 | 5/5 | False | 7925 | `8bf35f8f1a90305c19d89c5bdb0afa55096b4ed29e1ea3b67f2cff9ccc7a3bee` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2623 | 12989 | 5/5 | False | 9150 | `18ce09e57222e3c46e8b7d753ab5ce4f40661f1815f487514e38557b53bdce42` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `74462ce6f728158fce2737253e7442d53d31a424cc858d12a1ccea434570f199` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2480 | 4410 | 5/5 | False | 7816 | `aa4ff8b3ddb6dcb61a3b43901dbaa93a33c6bcb23b7c1740bd12bfca595ee801` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2588 | 5101 | 5/5 | False | 9651 | `6af9729a7eea8c2d8f3f7d9914f8a2d288e161586e2d213e779a6b8fe7d09190` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2413 | 3542 | 5/5 | False | 7815 | `8e207dd8e0c094313d9b75026dc39595b133b43a15263d6232ad358753e8f57f` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2546 | 3327 | 4/4 | False | 8462 | `f6155cc97e28c6819ee2bf9dbfe656ae84955f2d3687fe6b1fec32e51e35ed97` | `9cb78f100b87fefa558e0c4cb4bfa3c45afd43a0491b4ac62ef9b66ea977be41` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `1d18ba9f349306f667ee3281589225e34d04c45c630c42bd79893fcbf700cff9` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2364 | 8925 | 5/5 | False | 7848 | `4aacfad1cb55d09dda94b619ac2d83022ed2f1bed695f69802285ca9cd814c2e` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2410 | 2953 | 4/4 | False | 7851 | `eea48de83c50d3376cdcde0d72b6b71d1c3a7e19fc56038ffac93cf213aa89ae` | `2416f998323920e1681900d63ea82b411c016a338ff2c7d479ea3d5e80f0628f` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `5070c45ba773c9710ec00ea5df8afb10e8ca6c6b6bf93ca2415ed9c9ef75cf87` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1611 | 8905 | 5/5 | False | 5286 | `e2d7e2b48b899bba5731818751398bf015bf793beb8d0abfefa589ad1e5cdf66` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2251 | 6964 | 4/4 | False | 7997 | `c13c41c0f68b191f0e3e3fdd8bdd6a029400845643a1f7bad63d42df9826863a` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 1

WITH 304877, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2175 | 25570 | 5/5 | False | 7925 | `98d80d3ce20d040324860019d4d911214af96803f5a4197e1c80c878d77b8c14` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2616 | 12989 | 5/5 | False | 9150 | `da9218f80586234c6c9cbf46bd3a2815f6d3577d296b7617b07e51574e26dcd2` | `e7cbc7e9f59542b2f62f297275ae92949cb89c26297117d13fa069249ea9b0ee` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `4c3e738b6785ab5257595b0eaf037d8c50f91df5a98a45ccccc5b1a9b7bdc713` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2475 | 4410 | 5/5 | False | 7816 | `288935961c51f34c6d8e8316442dd2a3d4509a65b79866ba134e0e2fcec80539` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2588 | 5101 | 5/5 | False | 9651 | `3dbeb7fb3762ab3f03ca37f5c0279fd6a6cf9075cf17a4cb5269a9ddd0ddcce1` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2412 | 3542 | 5/5 | False | 7815 | `b39df550d9720e7fe817bb97996b1794d4a8f59db18e44b93e9672267d1bf45b` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2530 | 3327 | 4/4 | False | 8462 | `8c50814e063264f17b4a2b049389c3e31cc87945698e97e8aeefc040b3ca85c7` | `678fca3a48ca3570d3c70782909542a635d64692ebf93061125819dc064444b8` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `2009a5c2d90a4278d7ac5beb32d7c8eadf9c4527689f14d26b23db40744d20d0` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108249 | 8925 | 5/5 | True | 7848 | `8d1e83f20e893e00829483ea122f30a9e03040c7513cb4e1919888ca8408b88b` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 26946 | 2953 | 4/4 | True | 7851 | `5ca688e97dacbac9e58576324ad02eecd34a5f93798ebb194deab54496cb0c0c` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1612 | 8905 | 5/5 | False | 5286 | `6770cb6a74ad23d8d5424938ad227a8d174e39baf29f798622b9eac0d13642bb` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2251 | 6964 | 4/4 | False | 7997 | `c13c41c0f68b191f0e3e3fdd8bdd6a029400845643a1f7bad63d42df9826863a` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 2

WITH 304865, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2172 | 25570 | 5/5 | False | 7925 | `9d54557a0914f8eb7190b25aaeedd7ce4afff8db724e68440ce55184ba620993` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2619 | 12989 | 5/5 | False | 9150 | `0a17b72c0a7a324c99d5c1d24306369c5e03fa3e1b6037d2f560d72530c36388` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `c75ecedc87fb630df585eec27eea6e79a501c8b2d0c51d2c673ca939aef00c6d` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2476 | 4410 | 5/5 | False | 7816 | `8b4f789fbde4139fdd037941a2c46702b2b1e15c60ebeb7d22f3da30327296c9` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2589 | 5101 | 5/5 | False | 9651 | `5e04155dea44f6fb8e333af4646e418fd55a4b4b55e126f5784d0ac98e5e1a3b` | `bec6ab806759d2f683d443891cd8528c485d96720dcfae30b83371c2ace07c4b` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2412 | 3542 | 5/5 | False | 7815 | `c9ef284265e23e2c260a8e0891e12a9fd8ee11c725fa10c797d7666512951ac4` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2526 | 3327 | 4/4 | False | 8462 | `a019fa8e209fa8e979b55c224c4277db74b5870e2b2b7d104243d6042539a9c5` | `d507cef730306a46bace5967dad612aea35194ad6efb1c79c7b1c11160a9512c` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `e45c6011462945a3e27fc42025fca965ab6360f0634fb22ab2297ec1d923315a` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108244 | 8925 | 5/5 | True | 7848 | `29ecf57c4012599c08330075cdee82ee0b71d589b285588eaee1ec1e00ad0064` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 26945 | 2953 | 4/4 | True | 7851 | `66d859cfc7764b857192c30ed3b41e6fce6dce1c540f7016b238b55f448a6598` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `ccb394887fdc1a62fbb86cb17e0fc89453e3dd853847dc3fcf61a8e5284e10e4` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1608 | 8905 | 5/5 | False | 5286 | `cb10536d453739b5c4cd7ad5b6ce6f7462ed63958353b314c5855baffb8c5e38` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2251 | 6964 | 4/4 | False | 7997 | `c13c41c0f68b191f0e3e3fdd8bdd6a029400845643a1f7bad63d42df9826863a` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Held-out head

WITH 9305, WITHOUT 17440, complete 4/4, cheaper 4/4.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| markupsafe-orientation | 1904 | 2752 | 5/5 | False | 6641 | `f36b638c222a4d9f92e5557694369a54044c8ca74415ddab22ffc291f5d1a4ec` | `db0523c8894b532dfc2c5c965c6e4818bf0549e9a573034ff0a3d5463f295a47` |
| markupsafe-symbol | 2258 | 3427 | 4/4 | False | 7755 | `47595d60c607b8190e3c339d5a1fe2c475747f44332e1bfbd0d22fcf93ca5467` | `b55a20da53b778c03908f076ddef7fc9ecc008773a2621f425e5b01e38ca4d2c` |
| markupsafe-impact | 4129 | 6147 | 4/4 | True | 566 | `6f3128abd7fcff89b9aaf63b0d0fcd76a0031400217ff99b71623abf263aeab3` | `b2ed5e9d27bf319b068e5cdbb8eda97acb1103556ff5de13b542165c81bc58e8` |
| markupsafe-entrypoint | 1014 | 5114 | 5/5 | False | 3190 | `b2432a7c921e5ed225759f85a99e90c24bba7d609499f9429dbe119f0d60ea61` | `d52635a798622fe190733cbade14036e7353f88caf700d5360bf6764d6caf670` |

### Held-out base

WITH 15308, WITHOUT 17440, complete 4/4, cheaper 3/4.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| markupsafe-orientation | 1792 | 2752 | 5/5 | False | 6259 | `01780e144998ca07223187869e09a8e64cb8baeaa0eb7d7123d272542c82dbf5` | `db0523c8894b532dfc2c5c965c6e4818bf0549e9a573034ff0a3d5463f295a47` |
| markupsafe-symbol | 2462 | 3427 | 4/4 | False | 8079 | `ef1e6877a46abec1733d23ce6121890b68a54124adb414577221c7c3a08e38bd` | `b55a20da53b778c03908f076ddef7fc9ecc008773a2621f425e5b01e38ca4d2c` |
| markupsafe-impact | 4129 | 6147 | 4/4 | True | 566 | `6f3128abd7fcff89b9aaf63b0d0fcd76a0031400217ff99b71623abf263aeab3` | `06190fd2753e419a20f62716771c00aa584e4b819b09a1851b8f1d0cb68967fe` |
| markupsafe-entrypoint | 6925 | 5114 | 5/5 | True | 2898 | `cd71a7dd4927f1c34e9828a0e1f5f68392cfddfc2a8dbf9cd6085086b2fe03dc` | `d52635a798622fe190733cbade14036e7353f88caf700d5360bf6764d6caf670` |

## PR H R2

Identifier packets now carry the same capped root manifest as mixed packets, so the
final importer step can drop that manifest when the packet is over budget. That drop
adds 1 to `overview_omitted` and sets `complete` false. Head src changed, so the
counted JSON-grader eval was re-run twice, the raw grader twice, and the held-out
MarkupSafe suite once. Tokenizer: gpt-tokenizer 4.1.2 `o200k_base`, `--install-tokenizer`.

JSON-aware grader, two runs: WITH 80802 and 80800, WITHOUT 189294.
All 20 tasks complete. WITH is cheaper on 18/20. The only follow-up is
`branchlore-entrypoint`.

Raw grader, two runs: WITH 304918 and 304876, WITHOUT 189294. All 20
tasks complete after follow-up. WITH is cheaper on 15/20.

Held-out MarkupSafe, JSON grader: head WITH 9312, WITHOUT 17440, complete
4/4. Base WITH stays 15308.

Isolation base JSON is unchanged: WITH 141812 and 141771.

Identifier packets now attach the root manifest when the repo has one. Some
symbol packets gained `manifest`, and some dropped it and recorded
`overview_omitted`. BranchLore has no root `package.json`, `pyproject.toml`, or
`Cargo.toml`, so `branchlore-symbol` did not gain that field. Needles, gold,
commands, and the frozen suite were not changed.


### JSON-aware run 1

WITH 80802, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2171 | 25570 | 5/5 | False | 7925 | `0ccd937481602c8b321a116ac34c36791c2abe40a9acbb19b98d85b33ec58e5b` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2622 | 12989 | 5/5 | False | 9150 | `05cbc052963b8aa451ff0ea886d078bd70c0344fc5f1dc5094b6d84520fdda71` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `c9dc260b0bfb0b701628bfe0a72a8a08cad69cdfe1c5035f0f29581baa8a30c8` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2479 | 4410 | 5/5 | False | 7816 | `7089a723a771764e7053a08d19f73a858461e173ec466772dc94a72801348c38` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2588 | 5101 | 5/5 | False | 9651 | `2edfe81ae4849a76888cb3761d0ffa6068fbee236808d37fc9e79d7e82b081b9` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2414 | 3542 | 5/5 | False | 7815 | `7eaf7f6f1141018bad9c50ddb8dd3711151e97fef8f7abe21c458ad83e31412c` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2515 | 3327 | 4/4 | False | 8432 | `056b839e92425a4116ec5af3e7db188e35d550fdc2e770bf76465a2dab94bd03` | `80b62230e08f1ae55ac1171f8b5f595725aa36912511e97cf825e96cebe89a50` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `1d18ba9f349306f667ee3281589225e34d04c45c630c42bd79893fcbf700cff9` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2379 | 8925 | 5/5 | False | 7848 | `f5725bf5eca3445b1dc16de625c39a9bd807e48ecaaf11f1ec71da2788a186ee` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2416 | 2953 | 4/4 | False | 7872 | `d7eb6fd2a05783836dd5cfbe7f3ef021c8e9aa129f16bbaa4cbed599af33eb36` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1606 | 8905 | 5/5 | False | 5286 | `3c69b2963ccb866ec381cf6e52134fc72e7ad501d714c9c9cd52dd497311142c` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2245 | 6964 | 4/4 | False | 7994 | `0758f6b2c6d4dd6552f7638719ab0a1931dc78ffddd1e3f737433c0d9fcb1300` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### JSON-aware run 2

WITH 80800, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2173 | 25570 | 5/5 | False | 7925 | `25fcb0d563d571ca05d404050d7506bf37432f12b126c008dd0eff4ed30c434a` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2608 | 12989 | 5/5 | False | 9150 | `a6f7fbb9794fc699c0d598f652dba62bcbb5c64996cd97a76f8189b073d966b6` | `bc8fb5e5bddc85c5c3a79cb993e5dd2d935a2f810f150f56d3e5cd3e6147e6be` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `6a6797091a35ec2a9156906aaefc0ad88238cd359ebfa3b38a3e4d4dc463dc36` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2480 | 4410 | 5/5 | False | 7816 | `c70b29f387005655a9267188224bb09cc97c09db5c89911fc9c670db741b590b` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2594 | 5101 | 5/5 | False | 9651 | `c110335ec52a7c4ebab9626ceea1048e1ed35efe8eeaeeb408c22b110eaced96` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2416 | 3542 | 5/5 | False | 7815 | `3c66764198adb82fbfa3ab1f9016675952c624f27cd5157ea8bc41152f509fe2` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2528 | 3327 | 4/4 | False | 8432 | `58d4f9f77c4665871b35a0dbca41c49fcc491fc3f5e0e9665b43f37defc81940` | `9cb78f100b87fefa558e0c4cb4bfa3c45afd43a0491b4ac62ef9b66ea977be41` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `ab97554d96beb3b6078d71b305591c9e1b4fadac5198427ab35be7618c170f05` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2366 | 8925 | 5/5 | False | 7848 | `506b5f7f4ee05469e8a79851e8c47f5930f815f9488b8abe930eb77a132cf384` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2413 | 2953 | 4/4 | False | 7872 | `5341cc20251621b9ced36b8784e130c7695315a756cf7e19935d6e11e507cec3` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1610 | 8905 | 5/5 | False | 5286 | `a52bcd061e7fe39e63668c926808e75aa855f087b7d4abcc553690237af5c8cc` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2245 | 6964 | 4/4 | False | 7994 | `0758f6b2c6d4dd6552f7638719ab0a1931dc78ffddd1e3f737433c0d9fcb1300` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 1

WITH 304918, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2173 | 25570 | 5/5 | False | 7925 | `545de8c3641b70b9914cad7b3d5f552a504308f3cd7d82726d5206bb82fed490` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2626 | 12989 | 5/5 | False | 9150 | `466308bf4d6a009826c281743688c03c8fd0f92d81eb41db1c7dd9a6eb4ed97e` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `d9e4950af9ca04a91552e47e6f2bd11afcea5ad5ab46bdb400b42e25a6a71335` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2478 | 4410 | 5/5 | False | 7816 | `273ea5a850a00212a4e1dbef5fc8851b49f70bb6db0f73b2633dd63e7293803e` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2591 | 5101 | 5/5 | False | 9651 | `952e7e0d47b03c34fcfd56740ffd998a409d6b33bca49784f4d8968773de7ab3` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2411 | 3542 | 5/5 | False | 7815 | `329456f5cf4ada644f1a6a2b487729ab5770d826eaadfa334338cdd96f4bead4` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2557 | 3327 | 4/4 | False | 8432 | `47d992c5bba3410c6daf94eabbc6b5bc9eb09a9a677cfe1972f36bde530e2472` | `678fca3a48ca3570d3c70782909542a635d64692ebf93061125819dc064444b8` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `fe3f601b329c0952ae38c4c0ab3924b7701baf0f91a717c41488d2f3dced4247` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108249 | 8925 | 5/5 | True | 7848 | `17763e4ea9b815e7e6ccaf537172d64c3596f4dcbfe7276058aab5f22323cff7` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 26953 | 2953 | 4/4 | True | 7872 | `62923c8a3a5c38e4d819ffaf8714d17504570a76598b5ee95ddc97d9bbdea16e` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1612 | 8905 | 5/5 | False | 5286 | `1c6bf3271fc808c00ef93565c101e03a1aa320aff457a247e0b79a13ac0fbd79` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2245 | 6964 | 4/4 | False | 7994 | `0758f6b2c6d4dd6552f7638719ab0a1931dc78ffddd1e3f737433c0d9fcb1300` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 2

WITH 304876, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2171 | 25570 | 5/5 | False | 7925 | `81dc6091818da2e59abe30541ff79c08199d59b20d9a79cb752f1c43bee360ea` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2635 | 12989 | 5/5 | False | 9150 | `46b441de75a5bd241de683f1462de93b24d273c69d78d8faf8246c9c68de9f6a` | `a8507e832dfa9e4e3ab0563ffca42fcfd00550322e77657eb3dfa85d77a7c2aa` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `2e4fdd570085b544e7b0a660d336d30b3e1019ce09f16bc87e065589ca9c0dd5` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2478 | 4410 | 5/5 | False | 7816 | `b369e88f67403614e7a10afc50221d1d854d6c45c13ed6bde4ca9f330287b65c` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2589 | 5101 | 5/5 | False | 9651 | `e92de2fb15759d7c164497e2d9e6f74e3df8978d0984a2c6a4bf4f973f4e00f4` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2412 | 3542 | 5/5 | False | 7815 | `453b24991b12cb348c1d014aefb885a639d6c94c790c86b6a57a6126177ef686` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2524 | 3327 | 4/4 | False | 8432 | `61cc9fcf41a9259799cd4be847b6a77805f00926fb6435f2a5674af1883e6689` | `a88e280deac3fec9208f995650c9a3f6a2291d272204014aa50f1f1d75027725` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `1d18ba9f349306f667ee3281589225e34d04c45c630c42bd79893fcbf700cff9` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108238 | 8925 | 5/5 | True | 7848 | `2b582e18a582b795bb3bac545c27fc019dfa3980298099d9b05f659f47dbd048` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 26949 | 2953 | 4/4 | True | 7872 | `d10c70019da11e78baecbfd66a18ba9264a2dfaa27cc4b9558a551e14ba62f06` | `48afa047264aef1c234b4d9c64783c11453fb7d20cd1857703669b2a5cb92a22` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1612 | 8905 | 5/5 | False | 5286 | `d01c5c5c6b90734a09a3191b32feccc1f97fa55095de297eafedc760b2eb875f` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2245 | 6964 | 4/4 | False | 7994 | `0758f6b2c6d4dd6552f7638719ab0a1931dc78ffddd1e3f737433c0d9fcb1300` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Held-out head

WITH 9312, WITHOUT 17440, complete 4/4, cheaper 4/4.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| markupsafe-orientation | 1904 | 2752 | 5/5 | False | 6641 | `f36b638c222a4d9f92e5557694369a54044c8ca74415ddab22ffc291f5d1a4ec` | `db0523c8894b532dfc2c5c965c6e4818bf0549e9a573034ff0a3d5463f295a47` |
| markupsafe-symbol | 2265 | 3427 | 4/4 | False | 7776 | `644a992808d79d87bfdce8531425af3acf3cef252201d782c07aa45431c4d261` | `b55a20da53b778c03908f076ddef7fc9ecc008773a2621f425e5b01e38ca4d2c` |
| markupsafe-impact | 4129 | 6147 | 4/4 | True | 566 | `6f3128abd7fcff89b9aaf63b0d0fcd76a0031400217ff99b71623abf263aeab3` | `980ba3d45bb922def329375716d0329aa838cfc748cc694637f7f207959115c7` |
| markupsafe-entrypoint | 1014 | 5114 | 5/5 | False | 3190 | `b2432a7c921e5ed225759f85a99e90c24bba7d609499f9429dbe119f0d60ea61` | `d52635a798622fe190733cbade14036e7353f88caf700d5360bf6764d6caf670` |

## PR H R3

Identifier packets fit importers before the root manifest is attached. If the
manifest then does not fit, the packet drops it, adds 1 to `overview_omitted`,
and sets `complete` false. Head src changed, so the counted JSON-grader eval was
re-run twice, the raw grader twice, and the held-out MarkupSafe suite once.
Tokenizer: gpt-tokenizer 4.1.2 `o200k_base`, `--install-tokenizer`.
JSON-aware grader, two runs: WITH 80821 and 80838, WITHOUT 189294.
All 20 tasks complete. WITH is cheaper on 18/20. The only follow-up is
`branchlore-entrypoint`.

Raw grader, two runs: WITH 305329 and 305345, WITHOUT 189294. All 20
tasks complete after follow-up. WITH is cheaper on 15/20.

Held-out MarkupSafe, JSON grader: head WITH 9312, WITHOUT 17440, complete
4/4. Base WITH stays 15308.

Isolation base JSON is unchanged: WITH 141812 and 141771.

R2 JSON WITH was 80802 and 80800. R2 raw WITH was 304918 and 304876.
R2 held-out WITH was 9312.

Held-out was remeasured only. No held-out result was used to change the program.

### JSON-aware run 1

WITH 80821, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2175 | 25570 | 5/5 | False | 7925 | `5e7893cd1bf2c280d6ffba9545131c2e8a4d047c345258941521b2bcee0b426c` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2617 | 12989 | 5/5 | False | 9150 | `d7aef3599adae5eea093a4b8829a3ec5fa422a1734537b1b31120eba27e6a11e` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `56d511ab3c2b1cb58b30cc4012dd1830733236babc7fa9a878416d05de6c43de` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2476 | 4410 | 5/5 | False | 7816 | `748757a62e0f599484ed962f63eaced6de0e87f3846a75e318d5c1ea237cb7d0` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2590 | 5101 | 5/5 | False | 9651 | `de52931b7959ebdc18c3812e20496b9b7de0e26a34395ee41cd43f6aaa6e4803` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2411 | 3542 | 5/5 | False | 7815 | `c07d5b30d30bedaee1800a8236a259aa702e5e3db0bd6d1e406904744a93dd3a` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2527 | 3327 | 4/4 | False | 8432 | `e9ded29fd2e2a2b7f5dc951bb1a5d42defc10b41c008905560c3cf77622ee573` | `d0d82aa0c27a48eb40290f4ecd14eca3ab310ee9f15f1035b8c120d1a96ae77d` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `ec2938b65cab3f8ed24b0c39eadf68699eee5e877b83216d175e22967323a9b8` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2366 | 8925 | 5/5 | False | 7848 | `411196f7345d06475a0a8b3e9c6bd70d14b3f70d4b03b916021e43e250ce2c9f` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2424 | 2953 | 4/4 | False | 7916 | `754e23a2ec19319040cb965833b3f72d11ff37d21e717db2993df77f6d265e84` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1610 | 8905 | 5/5 | False | 5286 | `7271012271e932d6ba7e5f0321588101425f0ae64a76c99c94e35c84d07a8bdd` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2258 | 6964 | 4/4 | False | 8018 | `433316dedf1a3f481ecc42dd34a0d5ec8f61bb9c2329028806350dc394f8a6a1` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### JSON-aware run 2

WITH 80838, WITHOUT 189294, complete 20/20, cheaper 18/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2171 | 25570 | 5/5 | False | 7925 | `22733f5cfa149c8a1bcd4c48f4e3e33183d41acf482f657a0e80f31eda8b0e42` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2615 | 12989 | 5/5 | False | 9150 | `10661fc51dae29e5221ff941d215ca0e49522c94d2942077bf1c17311c3fe8c8` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `0e8a7a3525508135f01452042edf88efba073ca1dc1eba501518ec22bda5d042` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2480 | 4410 | 5/5 | False | 7816 | `69dde2effb62e3cea62debba0bec4ef41253f61bf4953244712715e76b557209` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2589 | 5101 | 5/5 | False | 9651 | `16ecb35f66d0f519aa0e886660bbab29adf5c4865b8b2aa3ac0da71bcde5043b` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `05e72079e961116abe89d182fe4a1088e0a1cbf3cba779b333ffc31e5c88b991` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2416 | 3542 | 5/5 | False | 7815 | `8c6e1a26ee0e8046bd5d2fe8791257c59328df85d81a13e17d5f0b7961cec75a` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2544 | 3327 | 4/4 | False | 8432 | `a992a1899ee68332379490c1abe409bef197689ccf8768da4f350979b52c7b90` | `d507cef730306a46bace5967dad612aea35194ad6efb1c79c7b1c11160a9512c` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `934ff04dfa8efa58cb1b69af87d015325444c86a679c8eaa478925331b045956` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 2364 | 8925 | 5/5 | False | 7848 | `71b0d0b2e200754685304febfd2ec79f4181dd4df0261165097ddf8b9e941e8c` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 2423 | 2953 | 4/4 | False | 7916 | `96f422ab872116e28d7cba9fb3fa2c454fbba03ebb28238315cd52a23c54099a` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 1700 | 538 | 5/5 | False | 5255 | `bfa82727721e894e288e3db5d1ee3bc35c9ac6051ce878dbcf0c11eb07c2f0c5` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1611 | 8905 | 5/5 | False | 5286 | `a6587fad82f050e91aec25e4b4869f0cac40361e90a6a469159166386cea3f6e` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2258 | 6964 | 4/4 | False | 8018 | `433316dedf1a3f481ecc42dd34a0d5ec8f61bb9c2329028806350dc394f8a6a1` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `f297cb3806db1e1c8402d304d9c3fc42c970f070f19c24393a92744a49c58610` |
| tomli-entrypoint | 1706 | 3997 | 4/4 | False | 5543 | `fa4e05e01f3abae5aeffcc2073f861a84a189352dd8e125015931597941a8cc7` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 1

WITH 305329, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2170 | 25570 | 5/5 | False | 7925 | `9ae3fdf452c2656aaae3bbaac7f1fc3fb3087b099b9d63a2485dc08d00dd365e` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2616 | 12989 | 5/5 | False | 9150 | `b70cdd4512e9260e7f5f38b211c1c1fde48f983dff90b932f648e8c329c4b417` | `a8507e832dfa9e4e3ab0563ffca42fcfd00550322e77657eb3dfa85d77a7c2aa` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `a94b9a385a43809bc20a12587c47b9792bfcdb06d3f3b361f276f297ab4eb533` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2477 | 4410 | 5/5 | False | 7816 | `5ab5be475039abf759b8dd804687fa25e19d6b4d8cb1c1ce5ab00c4436091373` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2590 | 5101 | 5/5 | False | 9651 | `950c72f44346d331e382d8d58a1df98223c8a85879782a3ff44e51811aaf7264` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `8c736075f3d400210b738f6c1ffcdcb066f5ef016d2cce58ea622e9ef8ef3f51` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2413 | 3542 | 5/5 | False | 7815 | `76bf9e93b2f72b77b3f65c53382b930581a4b744381e14805959561a1148d35f` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2517 | 3327 | 4/4 | False | 8432 | `dd21ee10e57e1f7fb5ca44150a35594c9766200f089d12d3b835c6797def56f7` | `678fca3a48ca3570d3c70782909542a635d64692ebf93061125819dc064444b8` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `e45c6011462945a3e27fc42025fca965ab6360f0634fb22ab2297ec1d923315a` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108246 | 8925 | 5/5 | True | 7848 | `322fc772eb3b7be106cc3bb33917d6230d87ce912b2001f4ba9d14f438c07be8` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 27413 | 2953 | 4/4 | True | 7916 | `2c49202986151020ac745299b76a8a9f79a757673716741b30803964c710bb8c` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1606 | 8905 | 5/5 | False | 5286 | `518282a5950c80c008341b40663381dcb90a05a5b8477a5b2602941612f3fb3b` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2258 | 6964 | 4/4 | False | 8018 | `433316dedf1a3f481ecc42dd34a0d5ec8f61bb9c2329028806350dc394f8a6a1` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `f297cb3806db1e1c8402d304d9c3fc42c970f070f19c24393a92744a49c58610` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Raw grader run 2

WITH 305345, WITHOUT 189294, complete 20/20, cheaper 15/20.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| branchlore-orientation | 2171 | 25570 | 5/5 | False | 7925 | `4d7ca5da517f0d091a826bc189ea289453140656f6a0d5bd1fd30433feb1e2ce` | `cf8a6e33b948bb11c56b509d6d96165bf31a0d4677505cd1980ed4a14ae84948` |
| branchlore-symbol | 2612 | 12989 | 5/5 | False | 9150 | `656a91a4e08d423d83fe4ba18b492be7ac3ab403f7dfb725626541c3dd2df591` | `887357054b6a3bcad83228d6ead31f1b558b2d3bb43d1744db42fd77352626ca` |
| branchlore-impact | 1047 | 29958 | 6/6 | False | 3971 | `bafa323f682000fc78b9f38e6ae4f2c42a3a7b1c3f780cc192d9dcfa4a1b951e` | `cacae407015ea2a0846fb3aef9fd014531d23060b713e37c51e57ad345d0a6a6` |
| branchlore-entrypoint | 44327 | 7906 | 6/6 | True | 7160 | `69c499f59dcfb1de8094563f0532efe0422456effa00f29806c2594685986fe6` | `6cfd49c7020745a69bac2f2031d826ca938eea2982595688c0c1398da8a92d68` |
| meldilorn-orientation | 2476 | 4410 | 5/5 | False | 7816 | `66ae9a3974c276014068e840db58eb98e31b8ecbf796200dd25b5b86d8d28c80` | `0d43bc82ec2093e856582c416a2149d77cee218c311ccf99e06a0d1efd2ce822` |
| meldilorn-symbol | 2589 | 5101 | 5/5 | False | 9651 | `6f554cd8f4e2e1d4c6226d7f44fcf29d38bb56480284b7b2f720a88abaf3d74c` | `16b4a84d9e2d7c27a8de3ed8fd9b746b1be3b03b31723dc467cd7c834cc6c29f` |
| meldilorn-impact | 914 | 15692 | 5/5 | False | 3577 | `03b9860e80b6042f418af878014fc5801958af9ca31b7d615da5bbf6116ad3ba` | `7c1e69989a2747535322e25cb2b8904986443468a248d0cfc2ab02c124d05142` |
| meldilorn-entrypoint | 2174 | 11325 | 5/5 | False | 7329 | `58a9d23de026b321f7a0d1756a543d665290bf3bca81a5e045da462368db0abb` | `a3c92f17ea68688bbd1812f7f4f4f3eec1a2da93343a7e6f837d697bcaf7fc16` |
| perelandra-orientation | 2414 | 3542 | 5/5 | False | 7815 | `ff330b28e10dfc90b5876c3fd8b8558d5c02a5d70945154b6b7450d50fd9c4cd` | `52d8d5f525c3bcfc360e3504645cff8a0d997da05a3037148bf79cadc991e0e2` |
| perelandra-symbol | 2523 | 3327 | 4/4 | False | 8432 | `7bafea03a68b9f2c0dfea3a807dcdf57231d08584b51cc5fb6d84c88499426f6` | `1d1ad1d6280b3a51ec26b7044a60bdecf894b047d5fdadb691a73b893f37dab8` |
| perelandra-impact | 1171 | 12827 | 6/6 | False | 4084 | `69b42be3f02c1cf3444605879196a5a64efde3a0c03deaa2a05b8e50d4d7aeb9` | `44268ed1b0a5976c6260a0aa80bcc63c75ee26bf1f388fc3a5d420cb21432892` |
| perelandra-entrypoint | 2169 | 7875 | 6/6 | False | 6872 | `657f17039f096723a191128dfb0908a793a65456bde16569da6d817f4f531605` | `91bff851f9e01fcb9c9bf8a11ee37e78cea9ec8893f86d46892109eadf606355` |
| ufo-orientation | 108255 | 8925 | 5/5 | True | 7848 | `475f760c8d7a1e21ca35cbcaf36b1b4e73d205d99f1405d34bde21a11acc0d69` | `2bc8418ad1c24b74291b8d8b0692d4b49d1d83f913df1cf4b5a49e9982dc2058` |
| ufo-symbol | 27414 | 2953 | 4/4 | True | 7916 | `af27fa9dac3359f36a24cf7f088860824ad11d7c257f9da113c78ab11f10ed2c` | `c6a44f52d3b639047089c5deac63e54324f05ad0a3cabd4a14e74ef16f8e1d27` |
| ufo-impact | 1048 | 7676 | 5/5 | False | 4027 | `95dc49fa3b2509119a754daad9712e1fa6a2d9759582317465d1c4c0ad280f91` | `6eed6e03153c2952ed18c182a43d9282488686fa7ef2e234890418f86f8afa17` |
| ufo-entrypoint | 82369 | 538 | 5/5 | True | 5255 | `934ae63e36ccb516d2e6cd65b35db61d1599ef632064f0d3701ab484b137c083` | `0fe51027a23876386253182c8d655e2092a080d7dfda15b4a195f26b24c0fe4e` |
| tomli-orientation | 1610 | 8905 | 5/5 | False | 5286 | `33a1fc2fa0f09902418185895d41c55cf33256db2a10c76cc67d5b3378d87afd` | `a9900d8b0e275fd4233afe56e26b3e0d9dfbcd76036df378908f7a14e517a4bc` |
| tomli-symbol | 2258 | 6964 | 4/4 | False | 8018 | `433316dedf1a3f481ecc42dd34a0d5ec8f61bb9c2329028806350dc394f8a6a1` | `9a2e497f35b2748c708302c71f1532ceee071c99e830500b6005bf49c3a357f0` |
| tomli-impact | 1111 | 8814 | 5/5 | False | 4083 | `a9921832d4d0a15957e039e1662ae7fcce8cd68091ee2df20acd8fe2b5df8810` | `9a651995f4859746a7208b4e9de286d5bca44039ec64c6f5ee039ad0170748e3` |
| tomli-entrypoint | 14693 | 3997 | 4/4 | True | 5543 | `d830de978bf46399ff7bfcbb0c5ff68291b6635903d6f379f9533b454f545a73` | `41fe2c8f728d713a5336db9f3742f47b3a569a58cb9dece4d48ac6ea5aae04db` |

### Held-out head

WITH 9312, WITHOUT 17440, complete 4/4, cheaper 4/4.

| Task | WITH | WITHOUT | Complete | Follow-up | MCP bytes | WITH sha256 | WITHOUT sha256 |
|---|---:|---:|---|---|---:|---|---|
| markupsafe-orientation | 1904 | 2752 | 5/5 | False | 6641 | `f36b638c222a4d9f92e5557694369a54044c8ca74415ddab22ffc291f5d1a4ec` | `db0523c8894b532dfc2c5c965c6e4818bf0549e9a573034ff0a3d5463f295a47` |
| markupsafe-symbol | 2265 | 3427 | 4/4 | False | 7776 | `7ff29e9537d71ecc38f46cf8b77bfb8ea4b6ee7c5e281adb27e78956bfa9339a` | `b55a20da53b778c03908f076ddef7fc9ecc008773a2621f425e5b01e38ca4d2c` |
| markupsafe-impact | 4129 | 6147 | 4/4 | True | 566 | `6f3128abd7fcff89b9aaf63b0d0fcd76a0031400217ff99b71623abf263aeab3` | `dd3c21526de3894394e0dd9ebd126c587f95ea1a018d8f33db932a642f73ad6f` |
| markupsafe-entrypoint | 1014 | 5114 | 5/5 | False | 3190 | `b2432a7c921e5ed225759f85a99e90c24bba7d609499f9429dbe119f0d60ea61` | `d52635a798622fe190733cbade14036e7353f88caf700d5360bf6764d6caf670` |

## PR 36 raw grader

The raw grader now decodes JSON string values before it matches needles
(`eval/completeness.py:84`). Needles, gold answers, the suite, the
tokenizer, and the thresholds stay the same.

The Dev Performance gate file
`/workspace/reviews/GATE-branchlore-pr36-cd50592-DP.md` was not on this
machine. The table below is a Linux reproduction. These numbers are not
gate numbers.

Source: Linux reproduction on 2026-12-31. Base src is
`2e4e87428e9f85dbbb345b28c3b71160c569cad6`. Head src is
`8ad65467b547f9131d7018c31c24be2a8c16e463`. The old grader is
`eval/completeness.py` from the base commit. The new grader is the
current raw grader. Tokenizer: gpt-tokenizer 4.1.2 `o200k_base`.
The binaries used linked grammars. `GIT_CONFIG_PARAMETERS` was unset.

Old raw grader: WITH is complete 20/20. WITH is cheaper than WITHOUT on
15/20 for base and for head. New raw grader: WITH is complete 20/20.
WITH is cheaper than WITHOUT on 20/20 for base and for head.

| Task | WITHOUT | old raw base | old raw head | new raw base | new raw head |
|---|---:|---:|---:|---:|---:|
| branchlore-orientation | 25570 | 2172 | 2173 | 2172 | 2172 |
| branchlore-symbol | 12989 | 1764 | 1755 | 1757 | 1764 |
| branchlore-impact | 29958 | 1047 | 1047 | 1047 | 1047 |
| branchlore-entrypoint | 7906 | 10787 | 10787 | 1295 | 1295 |
| meldilorn-orientation | 4410 | 2478 | 2475 | 2473 | 2471 |
| meldilorn-symbol | 5101 | 2434 | 2403 | 2420 | 2415 |
| meldilorn-impact | 15692 | 914 | 914 | 914 | 914 |
| meldilorn-entrypoint | 11325 | 1277 | 1277 | 1277 | 1277 |
| perelandra-orientation | 3542 | 2411 | 2408 | 2407 | 2410 |
| perelandra-symbol | 3327 | 1675 | 1680 | 1694 | 1683 |
| perelandra-impact | 12827 | 1157 | 1157 | 1157 | 1157 |
| perelandra-entrypoint | 7875 | 926 | 926 | 926 | 926 |
| ufo-orientation | 8925 | 108246 | 108248 | 2365 | 2369 |
| ufo-symbol | 2953 | 15543 | 15544 | 1438 | 1440 |
| ufo-impact | 7676 | 1048 | 1048 | 1048 | 1048 |
| ufo-entrypoint | 538 | 6642 | 6642 | 530 | 530 |
| tomli-orientation | 8905 | 1610 | 1609 | 1616 | 1607 |
| tomli-symbol | 6964 | 1335 | 1335 | 1335 | 1335 |
| tomli-impact | 8814 | 1111 | 1111 | 1111 | 1111 |
| tomli-entrypoint | 3997 | 11626 | 11626 | 719 | 719 |

Old raw tasks that stay above WITHOUT: `branchlore-entrypoint`,
`ufo-orientation`, `ufo-symbol`, `ufo-entrypoint`, `tomli-entrypoint`.
The new raw grader recovers all five.
