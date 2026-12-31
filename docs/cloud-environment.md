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

`.cursor/Dockerfile` starts from
`ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09`.
It fetches commit archives for BranchLore, libgit2, Tree-sitter, the five
downloaded grammars, and llama.cpp when `BRANCHLORE_WITH_LLAMA=1`. Each
archive is checked with SHA-512 before it is unpacked. SHA-256 may remain
as an optional informational field. It is never the sole digest. The
default pin is
`11362220eef79b0e4a7dd3ada2d2b605d9f2e731`. That commit's
`cmake/build-local-grammars.sh` already skips the Git checkout test when
`.git` is absent, and the parser checksum remains the integrity check.
The Dockerfile still contains the earlier sed workaround, but it does not
apply when the unpacked script already contains that archive-aware check.
Vendored Rust, TypeScript and TSX grammars come from that BranchLore
archive and are checked by the parser checksums in the same script.
`apt-get` keeps signature verification on. `/opt/branchlore` stays
root-owned and mode `0755`. The image does not `chown` that tree to
`ubuntu`.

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

## Passwordless sudo

Cloud Agent images run as `ubuntu` and expect passwordless `sudo` for
platform setup. This Dockerfile writes
`ubuntu ALL=(ALL) NOPASSWD:ALL` because that is the platform default.
The platform does not offer a narrower sudoers scope for the later clone
and privileged setup steps. Boot does not call `sudo`.

## Integrity and the remaining transport gap

The base image pull, `apt-get`, and HTTPS fetches are third-party. The
negotiated TLS group for those pulls is not verified, and
`X25519MLKEM768` is not guaranteed. The same is true of the optional
`static.rust-lang.org` download in the Rust second stage. Integrity does
not depend on that transport:

- the Ubuntu image is pinned by manifest digest
- every fetched source archive is checked with SHA-512
- `apt-get` verifies package signatures

A downgraded TLS session can still hide traffic metadata. It cannot replace
a pinned digest or a signed apt package without failing those checks. That
remaining transport gap is a known third-party fallback.

## Boot

`.cursor/environment.json` runs `bash .cursor/install-branchlore.sh` as
`install` during the Build. That step runs a full or incremental
`repomem index` of the cloned tree, then `repomem setup`. It does not
rebuild `repomem` into `/opt/branchlore` and does not run `sudo ldconfig`.
On `main`, that baked index is the index of `main`.

`start` runs `bash .cursor/install-branchlore.sh --background`. That
command takes `index.lock`, writes `in_progress` under that lock, and
then forks the indexer, so MCP can start at once. Only the lock-holding
child writes `index.pid` and the final state. A start that cannot get
the lock leaves status and PID unchanged. Incremental indexing of the
branch diff runs in the background. The script sets `umask 077`, refuses
a symlinked state directory, and writes logs under a `mktemp` directory
in the state tree. If `repomem index` returns `storage_busy`, the script
retries with bounded backoff before it writes `stale`.

The per-project directory is
`${HOME}/.local/share/branchlore/<sha256 of the canonical root>`.
`index.status`, `index.pid`, `health.txt` and `mcp-usage.jsonl` live in
that directory, not in the shared parent.

The indexer holds `flock` on `index.lock` for the whole run, including
status writes. If the `flock` command is missing, the script takes that
same lock with Python `fcntl.flock`. Status and health files are written to a per-run temp file
and then renamed. A background start that finds the lock busy returns
without writing status or PID. A manual `repomem index` or `repomem status` takes the same lock
before it writes `ready`. If the lock is held, that write is skipped, so
`in_progress` stays. SQLite `BEGIN IMMEDIATE` remains the single database
writer. An MCP call retries `storage_busy` for up to 30 seconds while that
writer finishes. A real disk error stays `storage_unavailable` and is not
retried. CLI commands keep the earlier 3 second wait.

The script always exits 0. A failed index or setup writes a fixed health
code to `health.txt`: `missing_binary`, `index_failed`, `setup_failed` or
`state_not_ready`. MCP `initialize` maps that code to a static sentence.
Free text from the file is never copied into `instructions`. The agent can
still work. A later successful index clears the health file. The boot log
under the state directory still holds the earlier failure.

Grok Build documents that `install` runs during a Build and that agents
start from the finished snapshot. `start` refreshes the index after
checkout.

## Freshness

A stale baked index must never give wrong answers. Every query still scans
the tree, refreshes changed files, and calls `verify_snapshot` before it
returns.

`index.status` is one of `ready`, `stale` or `in_progress`.

- A missing or invalid status file is `stale`. It is not `ready`.
- `in_progress` is reported only while `index.pid` names a live process.
- If that process is gone, the status is `stale`. A killed indexer does
  not stay `in_progress`.
- `ready` stays after later file edits. Queries still reread file bytes
  and call `verify_snapshot`. `ready` means the last finished index, not
  that the working tree is unchanged.

While the status is `in_progress` or `stale`, each MCP result carries
`index_status` with that value and a second content text:
`index_status=.... Do not treat this result as a finished index.`
Packet JSON stays in `content[0]` so existing byte checks still hold.

Status files are opened with `O_NOFOLLOW|O_NONBLOCK`, checked with
`fstat` for a regular file, and capped in size.

## Refresh the snapshot after a merge to main

1. Do not merge until Zachary approves.
2. After the merge, set `BRANCHLORE_COMMIT` to the merge SHA and set
   `BRANCHLORE_SHA512` to the SHA-512 of
   `https://github.com/Springerstine/BranchLore/archive/<merge SHA>.tar.gz`.
   `BRANCHLORE_SHA256` may stay as an optional informational field.
   The pin is `11362220eef79b0e4a7dd3ada2d2b605d9f2e731`, the merge of
   PR #31. A later merge to `main` still needs the same bump, because a
   commit cannot name its own merge SHA.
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
advertises only `search`, and compact instructions name only `search`. An
unknown tool in default mode tells the client to pass `--mcp-full`. An
unknown tool in compact mode tells the client to start the server without
`--compact`. `--mcp-full` restores the earlier tools and does not advertise
`search`.

`.cursor/mcp.json` starts one stdio server. `${workspaceFolder}` is the
project root.

Hosted Cloud Agents load MCP servers from the Grok Build web app and the
team dashboard. After this lands, add the same stdio command there if the
project file is not picked up.

## Usage log

Each MCP `tools/call` appends one JSON line to
`mcp-usage.jsonl` in the per-project state directory: `tool`, `bytes`,
`duration_ms`, `freshness`. The line holds no file contents and no secrets.
The directory must be private (`0700`). The file is opened with
`O_NOFOLLOW|O_CLOEXEC` and mode `0600`, and must be a regular file. The
file rotates at 1,000,000 bytes to `mcp-usage.jsonl.1`. Rotation refuses a
symlink.

Read it with:

```sh
repomem usage --root DIR --state-dir DIR
```

The report includes the latest rows, the rotated log, and a summary with
call count and bytes per tool plus p50 and p95 duration. An unreadable or
malformed log is an error. Query text is not stored.

## Add this to another repository

Copy the template under `templates/cloud-environment/` into the other
repository. Replace:

| Parameter | Meaning | Example |
|---|---|---|
| `BRANCHLORE_COMMIT` | Pinned engine commit | the merge SHA on `main` |
| `BRANCHLORE_SHA512` | SHA-512 of that commit archive | the hash of the archive for that SHA |
| `BRANCHLORE_SHA256` | Optional informational SHA-256 of that archive | never the sole digest |
| `BRANCHLORE_WITH_LLAMA` | `0` lexical-only, `1` link llama.cpp | `0` |
| workspace root | Indexed project | the other repo's checkout |

The template pin is
`11362220eef79b0e4a7dd3ada2d2b605d9f2e731`. After a later merge to
`main`, bump `BRANCHLORE_COMMIT` and `BRANCHLORE_SHA512` to that merge
commit before the next environment Build.

Rust product trees such as Meldilorn and a Rust kernel such as Perelandra
use the same files. Only the working tree changes. Keep `--state-dir`
outside that tree. Do not add GitHub Actions for this path.

### Rust toolchain hook

The BranchLore image does not install Rust. A Rust repository can add a
pinned toolchain in a second stage:

```dockerfile
FROM <the image built from this Dockerfile>
ARG RUSTUP_INIT_SHA512=<sha512 of the pinned rustup-init binary>
ARG RUST_TOOLCHAIN=1.84.0
RUN curl -fsSL -o /tmp/rustup-init https://static.rust-lang.org/rustup/archive/1.27.1/x86_64-unknown-linux-gnu/rustup-init \
    && echo "${RUSTUP_INIT_SHA512}  /tmp/rustup-init" | sha512sum -c - \
    && chmod 0755 /tmp/rustup-init \
    && /tmp/rustup-init -y --default-toolchain "${RUST_TOOLCHAIN}" \
    && rm -f /tmp/rustup-init
```

Pin the rustup-init digest and the toolchain version in that second stage.
The negotiated TLS group for `static.rust-lang.org` is not verified, and
`X25519MLKEM768` is not guaranteed. The SHA-512 check is the integrity
check for that download. SHA-256 may remain only as an optional
informational field.
`BRANCHLORE_EXTRA_STAGE=1` is reserved so a derived build can mark that the
hook ran. Leave it `0` in this image.

## Invariants

C++20, GPL-3.0-or-later, SQLite schema version 5, no excluded file bodies
in the database, byte-fresh queries, packet budget at most 4096 bytes,
unchanged secret filter, fail-closed path safety. MCP usage logging records
tool name, bytes, duration and freshness only. Architecture answers run a
final budget check after the report is assembled.
