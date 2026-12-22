---
name: bl-api-docs
description: Author BranchLore API reference documentation for CLI commands, MCP tools, JSON-RPC messages, evidence packets, operator JSON imports, error catalogs and compatibility changes.
---

# Document the contract a client can rely on

Apply the [boundaries](../branchlore/references/boundaries.md). Choose a
caller and one operation. Read the [CLI parser](../../../src/cli/main.cpp),
[MCP schema and dispatch](../../../src/mcp/server.cpp), and
[shared validation and response builder](../../../src/core/context.cpp).
If advertised and accepted inputs differ, report the discrepancy; do not
silently describe an aspirational contract.

Use this order for each entry:

1. **Purpose and authority:** who can call it, required initialization,
   startup-only settings, side effects and state lifetime. Distinguish a
   query that refreshes the index from a privileged operator action.
2. **Inputs:** name, wire type, required or optional, default, exact units,
   bounds, allowed values and incompatible combinations. For operator files
   include provenance and location restrictions. Mark absent versus null.
3. **Working example:** give a fixture invocation and label whether JSON is
   arguments, an envelope or a decoded packet. Show only real fields.
   Mark illustrative fragments explicitly. Never present a CLI-only action
   as a tool or invent an HTTP endpoint.
4. **Outputs and recovery:** include optional fields, partial success, error
   channel, retry conditions, stale identities and compatibility. Distinguish
   the MCP revision from the evidence packet schema version.

## Example: context after MCP initialization

One JSON-RPC request line for the registry fixture, with root and state
already bound by the server operator:

```json
{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"context","arguments":{"task":"stale","budget":{"bytes":4096}}}}
```

Decode the JSON string in `result.content[0].text` before checking evidence.
The byte limit applies to the packet, not the transport envelope. For an
otherwise valid request with a one-byte budget, expect a JSON-RPC error
`-32602` with `budget_too_small`. This is not a mixed `expand` response:
that can retain valid spans with `result.isError` set.

Verify one success and one rejection using the [Python client](../../../tests/first_slice.py)
or [Node client](../../../tests/client.mjs). For a changed contract list
old and new shapes, affected callers and the migration action.
