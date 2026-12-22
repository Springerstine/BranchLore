---
name: bl-docs
description: Create or update BranchLore documentation, tutorials, operator guides, troubleshooting runbooks and measured claims. Choose a documentation format when the request spans diagrams, GitHub pages or technical references.
---

# Write for the reader's next decision

Apply the [boundaries](../branchlore/references/boundaries.md). Identify the
reader: agent client, human operator, contributor or independent evaluator.
Keep [the README](../../../README.md) the public interface reference.

## Select the smallest useful deliverable

| Reader's question | Use |
|---|---|
| How do I perform or recover an operation? | The walkthrough below |
| Which objects collaborate, and in what order? | [UML and sequences](../bl-uml/SKILL.md) |
| Where does a request or piece of data go? | [Process and data flows](../bl-flow/SKILL.md) |
| Which events change what is allowed next? | [Implicit state machines](../bl-state-machine/SKILL.md) |
| What is stored, linked or invalidated? | [ER diagrams and data dictionaries](../bl-data-docs/SKILL.md) |
| What can a client send and receive? | [Interface reference](../bl-api-docs/SKILL.md) |
| Why choose this design over another? | [Architecture decision record](../bl-adr/SKILL.md) |
| How should contributors find and use this on GitHub? | [Repository documentation](../bl-github-docs/SKILL.md) |

Produce the requested content, not just an outline. For a chat request return
the document inline; when editing, extend the existing canonical page where
possible. Link companion views rather than duplicating facts. Name the scope
and separate implemented behavior, inference and proposed design.

## Operator walkthrough

1. Start from a task, not a list of internals. State required build features,
   root, state lifetime and placeholders. Check flags against [CLI parsing](../../../src/cli/main.cpp)
   and argument shapes against [MCP schemas](../../../src/mcp/server.cpp).
2. Run safe examples against inert fixtures with fresh state. Validate
   cited text, actual mode and one expected error. Show how to recover,
   such as re-querying rather than reusing an expired handle. Never publish
   a usable private identifier or automate interactive confirmation.
3. Label measured numbers by corpus, configuration, unit, denominator
   and exclusions. Separate payload from transport, synthetic from observed,
   available from tested, and local storage from local inference.
4. Keep examples portable, paths relative and language consistent with
   current JSON fields. Update affected skill links when headings move.

Return the corrected journey and what was actually tried. Mark privileged or
model-dependent examples as unrun unless independently demonstrated.

## Diagram delivery

Give each diagram a question as its heading, a one-sentence text alternative,
and relative links to the code or checks behind its claims. Prefer a fenced
`mermaid` block for GitHub. Use stable node IDs, quoted human labels where
needed, and explicit edge labels rather than color alone. Split dense views
by concern. Keep private names and data out of examples. Never upload a
diagram to an external renderer.

Trace one success and one exception against the source. When a trusted local
renderer is available, check the exact fence content for syntax, readability
and clipped labels. Distinguish source review, parsing, local rendering and
GitHub preview; do not claim checks you did not run.
