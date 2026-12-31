# Parameters

Copy `Dockerfile`, `environment.json`, `mcp.json` and `install-branchlore.sh`
into the target repository as `.cursor/Dockerfile`, `.cursor/environment.json`,
`.cursor/mcp.json` and `.cursor/install-branchlore.sh`.

| Parameter | Where | Default |
|---|---|---|
| `BRANCHLORE_COMMIT` | Dockerfile `ARG` | `11362220eef79b0e4a7dd3ada2d2b605d9f2e731` |
| `BRANCHLORE_SHA512` | Dockerfile `ARG` | `bc51790a8fd35467756c1d6e33c225b100606370e86ec286e41b458bd18db717aa1d3cc4b3664cea34b0a965b2d2d9efcbb44dccee49fb611f1dbb74b978b916` |
| `BRANCHLORE_SHA256` | Dockerfile `ARG`, informational only | `1f1c7de4aea170627ac4469f762f365368c7fc278311ac7d1f240b3d88a8b5b8` |
| `BRANCHLORE_WITH_LLAMA` | Dockerfile `ARG` | `0` |
| `BRANCHLORE_EXTRA_STAGE` | Dockerfile `ARG` | `0` |
| `${workspaceFolder}` | `mcp.json` `--root` | the repository that contains `.cursor/mcp.json` |
| `${userHome}/.local/share/branchlore` | `mcp.json` and install `--state-dir` | outside the indexed root |

The default MCP server advertises `task_context`, `outline`, `impact`,
`search` and `architecture`. `start` indexes in the background. After a
merge to `main`, set `BRANCHLORE_COMMIT` to the merge SHA and
`BRANCHLORE_SHA512` to the SHA-512 of that commit archive, then rebuild
the environment snapshot. `BRANCHLORE_SHA256` may stay as an optional
informational field. It is never the sole digest. The pin cannot name
the merge SHA before the merge exists.

For Meldilorn or Perelandra, keep these files the same and let
`${workspaceFolder}` name that repository. Add a pinned Rust toolchain in a
second Dockerfile stage, as documented in `docs/cloud-environment.md`.
Change `BRANCHLORE_COMMIT` only when you intend to bake a newer engine.
