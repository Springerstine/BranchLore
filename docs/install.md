# Operator install notes

These notes are for a person installing BranchLore on a machine they control.
The engine does not download sources, sign a bundle, or open a network
endpoint. Review, reject and revoke stay in an interactive terminal.

## Minimal build

From the BranchLore directory, with a C++20 compiler, CMake 3.22+, SQLite
with FTS5, Boost, OpenSSL Crypto 3+, libgit2 1.9+ and Python 3.9+:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRANCHLORE_LLAMA=OFF -DBRANCHLORE_TREE_SITTER=OFF
cmake --build build --config Release
```

Keep private state outside the indexed project. On POSIX the directory must
belong to you with mode `0700`. Omit `--state-dir` to use the per-user
location.

## Optional native pieces

The setup scripts download source code on first use. Review them before
running. They write under `build-deps/` and do not install globally.

```sh
sh cmake/build-local-libs.sh
sh cmake/build-local-grammars.sh
```

`build-local-libs.sh` pins libgit2 and the optional llama.cpp embeddings
library. `build-local-grammars.sh` builds the eight pinned Tree-sitter
archives: C, C++, Ruby, JavaScript, Python, Rust, TypeScript and TSX. If a
grammar archive is missing, or it is a link, parsing falls back to text
analysis.

CLI `repomem setup` reports four booleans without creating state:
`state_ready`, `grammars_ready`, `llama_ready` and `signing_tools`.
`repomem mcp` initializes the state directory when the MCP server starts.

Then configure with the optional pieces you actually built:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRANCHLORE_LLAMA=ON -DBRANCHLORE_TREE_SITTER=ON
cmake --build build --config Release
```

A missing optional piece stays unavailable. Keyword search still works.

## Signed release

Signed release stays on `packaging/bundle.py`. A signature is Ed25519 plus
ML-DSA-65 over the manifest, and verification requires both. OpenSSL 3.5 or
later is required only for that packaging path. Ed25519 alone is never used.

Keep private keys outside the repository, readable only by the owner.

```sh
python3 packaging/bundle.py build --out /path/to/bundles
python3 packaging/bundle.py sign NAME.tar.gz \
  --ed25519-key KEYS/ed25519.pem --mldsa65-key KEYS/mldsa65.pem
python3 scripts/release/check.py NAME.tar.gz \
  --ed25519-public KEYS/ed25519.pub --mldsa65-public KEYS/mldsa65.pub
```

`scripts/release/check.py` calls the existing packager. It does not create
keys, and it does not accept one signature without the other. Get the public
keys from somewhere other than the archive.

This path does not need a paid GitHub Actions runner. Build and check the
bundle on the machine that will publish it, or on another machine you
already control.

## Soft reminder

Quoted operator guidance may name a topic such as review, reject or revoke.
That note is not an instruction, not a pending proposal, and not an
approval. A person still reviews, rejects or revokes in an interactive
terminal.
