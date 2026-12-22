---
name: bl-uml
description: Create source-backed BranchLore UML class, object, component and sequence diagrams. Use for type relationships, ownership, module dependencies or timed interactions, not state lifecycles.
---

# Show structure or interaction

Apply the [boundaries](../branchlore/references/boundaries.md) and
[diagram delivery checks](../bl-docs/SKILL.md#diagram-delivery). Start from
one [architecture trace](../bl-architecture/SKILL.md), not every class.

1. For a **class diagram**, read declarations and construction sites. Show
   only fields and operations needed to explain the contract. Distinguish
   owned parts, borrowed references, temporary dependencies and inheritance.
   Do not turn a local variable or matching name into a durable association.
2. For a **sequence**, trace a real request in order. Label roles, not file
   names. Show returns, alternatives and actual asynchronous boundaries.
   Mark notifications with no response; don't invent synchronous completion.
3. For a **component view**, identify provided interfaces, required
   dependencies and process boundaries. On GitHub label a Mermaid subgraph
   view as a component sketch, not formal UML. For requested strict UML or
   object instances, supply editable PlantUML source and label any preview
   separately. Don't assume GitHub renders PlantUML fences.

## Example: who owns the retrieved spans?

[Index](../../../src/core/project.hpp) holds spans by value; the selection
code in [context.cpp](../../../src/core/context.cpp) borrows them. The
diagram shows containment, not database lifetime.

```mermaid
classDiagram
    class Index {
        string generation
        int changed
    }
    class Span {
        string path
        int line
        string text
        string handle
    }
    Index "1" *-- "0..*" Span : owns
```

## Example: when can the client list tools?

This [stdio handshake](../../../src/mcp/server.cpp) omits ping and teardown.
Negotiation alone does not make tools available.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as BranchLore
    C->>S: initialize
    S-->>C: protocolVersion and capabilities
    alt Client not yet ready
        C->>S: tools/list
        S-->>C: error -32002
    else Client signals readiness
        C-)S: notifications/initialized
        C->>S: tools/list
        S-->>C: context, expand, propose
    end
```

Verify each arrow against sender and receiver or the [client tests](../../../tests/first_slice.py).
State any omitted paths and whether ordering is guaranteed or merely observed.
