---
name: bl-mcp
description: Maintain BranchLore MCP protocol negotiation, strict tool schemas, JSON-RPC IDs, stdio framing, cancellation and Python/Node client parity.
---

# Prove a real protocol exchange

Apply the [boundaries](../branchlore/references/boundaries.md). Check
[server.cpp](../../../src/mcp/server.cpp), [Python client](../../../tests/first_slice.py)
and [Node client](../../../tests/client.mjs).

1. Launch the trusted binary against an inert fixture. Try a pre-initialization
   list, negotiate `2025-06-18`, notify initialized, then list tools. Default
   tools are `task_context`, `outline`, `impact`, `search`, `architecture`.
   `--mcp-full` restores the earlier tools. No approval or runtime path override.
2. Test a valid invocation, malformed argument, unknown field and insufficient
   budget. Distinguish protocol errors from `result.isError`. Decode
   `content[0].text` before comparing to CLI. Verify request IDs, notification
   silence and newline framing. Keep diagnostics off stdout.
3. Cancel a queued request while a synthetic writer holds the lock. Confirm
   no late reply, successful ping, clean EOF and persistence on restart.
   Suppressing a response does not mean inference was interrupted.

```sh
ctest --test-dir build -C Release -R '^(first_slice|node_client)$' --output-on-failure
```

Check both names ran. Report wire and payload costs separately. Route a
working protocol with poor model adoption to [bl-tool-fit](../bl-tool-fit/SKILL.md).
