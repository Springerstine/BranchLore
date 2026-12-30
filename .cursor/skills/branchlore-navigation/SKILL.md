---
name: branchlore-navigation
description: Use when you need to find code, symbols, or context in a repository and BranchLore (repomem) is available. Use BranchLore before grep loops or read loops.
---

# BranchLore navigation

## When to use

- Use this skill before you search a repository with grep or read many files.
- Use it when you must find a symbol, a caller, an importer, or the files for a task.

## Steps

1. Check that BranchLore is installed. Run `repomem --version` or the MCP tool list.
2. Check index health. If the index is missing, stale, or busy, say so. Then use direct reads.
3. Ask BranchLore for the task context first. Use the compact result.
4. Expand only the handles that the task needs.
5. Read a small file directly when a direct read is cheaper than a BranchLore call.
6. Keep BranchLore state outside the repository.

## Rules

- Do not index files that can hold secrets, such as `.env` files, unless the repository allowlist permits them.
- Do not paste large BranchLore results into a report. Cite the paths and handles.
- If BranchLore is not available, do the work with direct reads. Do not install BranchLore from an unverified source.
- A BranchLore download must follow the post-quantum fetch path that Dev Networking and Dev Security approve. Do not add a new download path.
