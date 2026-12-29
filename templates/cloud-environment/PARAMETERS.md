# Parameters

Copy `Dockerfile`, `environment.json`, `mcp.json` and `install-branchlore.sh`
into the target repository as `.cursor/Dockerfile`, `.cursor/environment.json`,
`.cursor/mcp.json` and `.cursor/install-branchlore.sh`.

| Parameter | Where | Default |
|---|---|---|
| `BRANCHLORE_GIT_URL` | Dockerfile `ARG` | `https://github.com/Springerstine/BranchLore.git` |
| `BRANCHLORE_COMMIT` | Dockerfile `ARG` | `eac1c8841016eb138e4ec1a48518a4c143c33eb3` |
| `BRANCHLORE_SHA256` | Dockerfile `ARG` | `56f8e31e138a83e676a646cd1e12f3d3860b2aba151d3e58e4880cdbf79155d2` |
| `BRANCHLORE_WITH_LLAMA` | Dockerfile `ARG` | `0` |
| `BRANCHLORE_EXTRA_STAGE` | Dockerfile `ARG` | `0` |
| `${workspaceFolder}` | `mcp.json` `--root` | the repository that contains `.cursor/mcp.json` |
| `${userHome}/.local/share/branchlore` | `mcp.json` and install `--state-dir` | outside the indexed root |

The default MCP server advertises `task_context`, `outline`, `impact`,
`search` and `architecture`. `start` indexes in the background. After this
PR merges, set `BRANCHLORE_COMMIT` to the merge SHA and `BRANCHLORE_SHA256`
to the SHA-256 of that commit archive, then rebuild the environment
snapshot. The pin cannot name the merge SHA before the merge exists.

For Meldilorn or Perelandra, keep these files the same and let
`${workspaceFolder}` name that repository. Add a pinned Rust toolchain in a
second Dockerfile stage, as documented in `docs/cloud-environment.md`.
Change `BRANCHLORE_COMMIT` only when you intend to bake a newer engine.
