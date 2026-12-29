# Parameters

Copy `Dockerfile`, `environment.json`, `mcp.json` and `install-branchlore.sh`
into the target repository as `.cursor/Dockerfile`, `.cursor/environment.json`,
`.cursor/mcp.json` and `.cursor/install-branchlore.sh`.

| Parameter | Where | Default |
|---|---|---|
| `BRANCHLORE_COMMIT` | Dockerfile `ARG` | `375bf4e44b662b7644d4310c47b13ad0bf69fe93` |
| `BRANCHLORE_SHA256` | Dockerfile `ARG` | `f8362e2fe0a80a9790b53ef38dcd00fc39b6c4f76a8c9b862b1240e3f0c86ab1` |
| `BRANCHLORE_WITH_LLAMA` | Dockerfile `ARG` | `0` |
| `BRANCHLORE_EXTRA_STAGE` | Dockerfile `ARG` | `0` |
| `${workspaceFolder}` | `mcp.json` `--root` | the repository that contains `.cursor/mcp.json` |
| `${userHome}/.local/share/branchlore` | `mcp.json` and install `--state-dir` | outside the indexed root |

The default MCP server advertises `task_context`, `outline`, `impact`,
`search` and `architecture`. `start` indexes in the background. After a
merge to `main`, set `BRANCHLORE_COMMIT` to the merge SHA and
`BRANCHLORE_SHA256` to the SHA-256 of that commit archive, then rebuild
the environment snapshot. The pin cannot name the merge SHA before the
merge exists.

For Meldilorn or Perelandra, keep these files the same and let
`${workspaceFolder}` name that repository. Add a pinned Rust toolchain in a
second Dockerfile stage, as documented in `docs/cloud-environment.md`.
Change `BRANCHLORE_COMMIT` only when you intend to bake a newer engine.
