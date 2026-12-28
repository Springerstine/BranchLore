# Parameters

Copy `Dockerfile`, `environment.json`, `mcp.json` and `install-branchlore.sh`
into the target repository as `.cursor/Dockerfile`, `.cursor/environment.json`,
`.cursor/mcp.json` and `.cursor/install-branchlore.sh`.

| Parameter | Where | Default |
|---|---|---|
| `BRANCHLORE_GIT_URL` | Dockerfile `ARG` | `https://github.com/Springerstine/BranchLore.git` |
| `BRANCHLORE_COMMIT` | Dockerfile `ARG` | `eac1c8841016eb138e4ec1a48518a4c143c33eb3` |
| `BRANCHLORE_WITH_LLAMA` | Dockerfile `ARG` | `0` |
| `${workspaceFolder}` | `mcp.json` `--root` | the repository that contains `.cursor/mcp.json` |
| `${userHome}/.local/share/branchlore` | `mcp.json` and install `--state-dir` | outside the indexed root |

The default MCP server advertises `task_context`, `outline`, `impact`,
`search` and `architecture`. `start` indexes in the background. After each
merge to `main`, rebuild the environment snapshot. If the engine commit
changed, update `BRANCHLORE_COMMIT` first.

For Meldilorn or Perelandra, keep these files the same and let
`${workspaceFolder}` name that repository. Change `BRANCHLORE_COMMIT` only
when you intend to bake a newer engine.
