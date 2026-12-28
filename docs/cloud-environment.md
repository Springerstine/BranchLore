# Cloud environment

This repository can bake BranchLore into a Grok Build Cloud Agent image and
index the working tree at boot. The engine stays lexical-only unless a build
flag turns llama.cpp on. MCP is stdio only. Nothing here opens a network
listener.

## Why a Dockerfile

[Cloud environment setup](https://cursor.com/docs/cloud-agent/setup.md)
recommends the default image plus `baseInstall` for most repositories.
[Docker image](https://docs.grok.com/build/agents-window/cloud-agent/docker-image.md)
is for a custom OS or pinned toolchain versions.

This setup uses a Dockerfile because:

- Ubuntu 24.04 ships libgit2 1.7.2 and Tree-sitter 0.20.8. BranchLore needs
  libgit2 1.9+ and Tree-sitter 0.25+.
- The image must prebuild `repomem` at a pinned BranchLore commit and install
  it outside any working tree, including when the working tree is another
  repository.
- A Dockerfile replaces the default image. `baseInstall` would keep that
  image, but it runs after clone and would rebuild or reinstall on each full
  Build unless the same pins lived in a script.

The Dockerfile installs `git` and `sudo` and does not `COPY` the project.

## What the image contains

`.cursor/Dockerfile` clones BranchLore at the commit in `BRANCHLORE_COMMIT`,
builds libgit2 v1.9.3 and Tree-sitter v0.25.10, builds the eight pinned
grammar archives, and installs a Release `repomem` to `/opt/branchlore`.
llama.cpp stays off unless `BRANCHLORE_WITH_LLAMA=1`.

The Docker image cannot hold an index of `main`. The schema and the Docker
image notes forbid `COPY` of the working repository, and Grok Build clones
that repository after the image exists. The Build `install` step writes the
index into `${HOME}/.local/share/branchlore`, mode `0700`, outside the
indexed root. That directory is part of the snapshot disk.

[environment.schema.json](https://www.cursor.com/schemas/environment.schema.json)
defines `agentCanUpdateSnapshot`. It defaults to true for snapshot-based and
default-base environments, and it is always false when the base is `build`
or `image`. This file sets `"agentCanUpdateSnapshot": false`.

## Boot

`.cursor/environment.json` runs `bash .cursor/install-branchlore.sh` as
`install` during the Build. That step rebuilds `repomem` when this checkout
is BranchLore and `HEAD` differs from `/opt/branchlore/COMMIT`, then runs a
full or incremental `repomem index` of the cloned tree, then `repomem setup`.
On `main`, that baked index is the index of `main`.

`start` runs `bash .cursor/install-branchlore.sh --background`. The MCP
server can start at once. Incremental indexing of the branch diff runs in
the background under `flock` on `index.lock`. Status is written by rename
to `index.status`. SQLite `BEGIN IMMEDIATE` remains the single database
writer. An MCP call retries `storage_unavailable` for up to 30 seconds
while that writer finishes. CLI commands keep the earlier 3 second wait.

The script always exits 0. A failed index or setup writes a short note to
`health.txt`. The MCP `initialize` result includes that note in
`instructions`. The agent can still work.

Grok Build documents that `install` runs during a Build and that agents
start from the finished snapshot. `start` refreshes the index after
checkout.

## Freshness

A stale baked index must never give wrong answers. Every query still scans
the tree, refreshes changed files, and calls `verify_snapshot` before it
returns. While `index.status` is `in_progress` or `stale`, each MCP result
carries `index_status` with that value. The server instructions say not to
treat such a result as a finished index. Packet JSON stays the same as the
CLI so existing byte checks still hold.

## Refresh the snapshot after a merge to main

1. Merge to `main` only after Zachary approves.
2. If the engine commit changed, set `BRANCHLORE_COMMIT` in
   `.cursor/Dockerfile` to that merge SHA.
3. Start a new environment Build so the image, the baked index of `main`,
   and the snapshot are rebuilt.
4. Do not reuse a snapshot whose baked index is older than `main` without
   that Build. Boot still rereads file bytes, but a fresh snapshot keeps
   the incremental index small.

`agentCanUpdateSnapshot` cannot be turned on for this Dockerfile base, so
an agent cannot refresh the snapshot itself.

## MCP

The stdio command, from `src/cli/main.cpp` and `src/core/contract.cpp`, is:

```sh
repomem mcp --root DIR --state-dir DIR
```

Confirmed from `src/mcp/server.cpp`: `initialize` returns an `instructions`
field. The default server advertises `task_context`, `outline`, `impact`,
`search` and `architecture`. Call `task_context` first. `--mcp-full`
advertises the earlier tools plus `outline` and `architecture`. `--compact`
advertises only `search`.

`.cursor/mcp.json` starts one stdio server. `${workspaceFolder}` is the
project root.

Hosted Cloud Agents load MCP servers from the Grok Build web app and the
team dashboard. After this lands, add the same stdio command there if the
project file is not picked up.

## Usage log

Each MCP `tools/call` appends one JSON line to
`${HOME}/.local/share/branchlore/mcp-usage.jsonl`: `tool`, `bytes`,
`duration_ms`, `freshness`. The line holds no file contents and no secrets.
The file rotates at 1,000,000 bytes to `mcp-usage.jsonl.1`.

Read it with:

```sh
repomem usage --root DIR --state-dir DIR
```

or by reading the JSONL file. Query text is not stored.

## Add this to another repository

Copy the template under `templates/cloud-environment/` into the other
repository. Replace:

| Parameter | Meaning | Example |
|---|---|---|
| `BRANCHLORE_GIT_URL` | Engine source | `https://github.com/Springerstine/BranchLore.git` |
| `BRANCHLORE_COMMIT` | Pinned engine commit | the merge SHA on `main` |
| `BRANCHLORE_WITH_LLAMA` | `0` lexical-only, `1` link llama.cpp | `0` |
| workspace root | Indexed project | the other repo's checkout |

Rust product trees such as Meldilorn and a Rust kernel such as Perelandra
use the same files. Only the working tree changes. Keep `--state-dir`
outside that tree. Do not add GitHub Actions for this path.

## Invariants

C++20, GPL-3.0-or-later, SQLite schema version 5, no excluded file bodies
in the database, byte-fresh queries, packet budget at most 4096 bytes,
unchanged secret filter, fail-closed path safety. MCP usage logging records
tool name, bytes, duration and freshness only.
