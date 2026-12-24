---
name: bl-structure
description: Develop BranchLore Tree-sitter parsing, repository maps, build declarations, impact slices, graph expansion, syntax caches and resolution uncertainty.
---

# Show the basis of each link

Apply the [boundaries](../branchlore/references/boundaries.md). Inspect
[extraction](../../../src/adapters/structure.cpp) and
[fixture expectations](../../../tests/structure.py). For the relationship
under study write down its path, line, symbol, basis, possible target and gap.

1. Exercise definitions and calls in supported C, C++, Ruby, JavaScript or Python.
   Include an ambiguous spelling, dynamic target, broken parse and unsupported
   template. Keep textual evidence searchable without claiming resolution.
2. Change only a call body, then introduce a second candidate without
   changing the caller. Check incoming and outgoing one-hop results.
   Require current [imported bindings](../bl-imports/SKILL.md) for external resolution.
3. Compare `repo_map`, anchored `impact_slice` and ordinary `find_code`
   with graph off/on, then `--retrieval graph` (no `evidence`) and
   `graph_spans` (the linked lines). Check the inline span and serialized
   budget separately from relationship metadata. Never run a declared build or test.

```sh
ctest --test-dir build -C Release -R '^structure$' --output-on-failure
```

The [grammar script](../../../cmake/build-local-grammars.sh) patches two
scanners. For parser memory work, build the grammars with the sanitizers too,
as described there: without that an overflow in a grammar can go unseen.

Report parsed versus eligible counts and gaps. A passing fallback suite
alone does not demonstrate a grammar was loaded.
