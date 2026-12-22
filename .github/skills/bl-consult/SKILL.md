---
name: bl-consult
description: Use BranchLore as a local evidence consumer to find code, trace impact, cite a current source line or reuse approved repository decisions. Not for changing the retrieval engine.
---

# Ask for evidence before guessing

Apply the [boundaries](../branchlore/references/boundaries.md). Confirm the
authorized repository and local client. Skills do not start a server or grant
access. If no client is connected, use the [CLI equivalent](../../../README.md#read-evidence)
with explicit root and external state, or report that access is unavailable.

1. Send one focused `context` request using a distinctive code term. For
   the registry fixture the **arguments**, not a JSON-RPC envelope, are:

   ```json
   {"task":"stale","budget":{"bytes":4096}}
   ```

2. Read `mode`, coverage, unknowns, omitted spans and checks. Cite a relative
   path and one-based line from `evidence`. In this fixture verify `check.txt:2`.
   For impact use `view: "impact_slice"` and current `anchors`; a relationship
   is not proof of runtime behavior.
3. To re-read an exact span, call `expand` with `handles` containing the
   returned handle and the same nested `budget`. Never fabricate handles.
   On `stale_handle` re-query current context. If budget fails, narrow the
   question or increase within the caller's cap; do not retry unchanged.

Answer with **source / applicable approved guidance / remaining uncertainty**.
Do not propose or change state just to answer a lookup.
