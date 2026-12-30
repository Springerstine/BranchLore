# Parameters

Copy `Dockerfile`, `environment.json`, `mcp.json` and `install-branchlore.sh`
into the target repository as `.cursor/Dockerfile`, `.cursor/environment.json`,
`.cursor/mcp.json` and `.cursor/install-branchlore.sh`.

| Parameter | Where | Default |
|---|---|---|
| `BRANCHLORE_COMMIT` | Dockerfile `ARG` | `10921cde910e68c1a0c5481198530848c68378c5` |
| `BRANCHLORE_SHA512` | Dockerfile `ARG` | `a74195559222886f91bd11acfb3582b13771c3b9b1779f82c25da69a7708442171d17cdadd9e601d748fca5820c69614896d0eb573d4529028f3293362525e5d` |
| `BRANCHLORE_SHA256` | Dockerfile `ARG`, informational only | `f679a2f73f1f73c86b82a9b3c069480baded6d53e13bc81fcdc397dd0397fd64` |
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
