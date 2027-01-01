---
name: branchlore-ui-ux
description: "Use when you design, change, or review any user-facing surface of BranchLore (repomem CLI, error text, MCP/JSON output, usage records, local HTML reports, docs)."
---
Load ux-laws and ui-deslop first. This skill adds project rules and never weakens them.

## Surfaces
- CLI: the `repomem` binary. It has no interactive graphical app.
- MCP: a local stdio server with newline-delimited JSON-RPC.
- Usage records: local aggregate counts in `stats.sqlite`.
- Reports: local HTML files from `repomem report`, written outside the indexed root.
- Docs: `README.md` is the public interface reference. Other docs are in `docs/`.

## Users
- Agent clients, human operators, contributors, and independent evaluators.
- Only a human operator approves, rejects, or revokes decisions. Agents can only propose them.

## Visual identity or output style
- The CLI help states "Output is JSON." Results use one serialized JSON line on stdout.
- Cite source with a relative path, line numbers, exact text, and a handle.
- Keep separate evidence types: source, structure, reviewed memory, and check reports.
- HTML reports use plain HTML with a report title, the snapshot ID, tables, and lists.
- Report graphs use line stroke `#444`, node fill `#dbeafe`, and node stroke `#1d4ed8`.
- Brand colors and fonts: TBD: confirm with Zachary.

## Key components and patterns
- Arguments accept `--flag value` and `--flag=value`. Common settings are `--root`, `--state-dir`, and `--budget-bytes`.
- Help, the parser, and MCP schemas come from one table in `src/core/contract.cpp`.
- `--help` and `-h` print text. `--help --json` prints machine-readable help.
- Command help separates Required and Options. Each option shows its accepted values, default, and dependent flags.
- Exit 0 means success. Exit 1 means an error or a result that contains `errors`.
- CLI errors go to stderr as JSON with `error` and, where defined, `message`. Usage errors add valid flags and a `help` command.
- MCP default tools: `task_context`, `outline`, `impact`, `search`, `architecture`. `--mcp-full` adds earlier tools.
- MCP returns JSON in `result.content[0].text`, with `isError` and `index_status`. The default budget is 4,096 bytes.
- Usage records hold numbers, times, and operation names. `BRANCHLORE_STATS=0` turns them off.

## Tone
- Write in ASD-STE100. Use short sentences and the active voice.
- State what happened and the next action, for example "Files changed during the request. Try again."
- State the limits of each result. Do not present an observation as proof.

## Accessibility
- Keep the JSON help and plain-text help alternatives.
- Keep HTML reports in `lang="en"` with a title, headings, and table headers.
- Give each documentation diagram a question as its heading, a one-sentence text alternative, and labeled edges.
- Accessibility requirements for terminal and report users: TBD: confirm with Zachary.

## Do
- Change a CLI option in the shared contract table, and keep CLI and MCP behavior the same.
- Name the wrong parameter and its accepted values. Name an unknown flag by its argument position.
- Put all correction details in an MCP refusal message, because some clients show only that message.
- Preserve citations, unknowns, exclusions, omission counts, provenance, and stale-state refusals.
- Keep usable evidence and per-item errors when a mixed request has unavailable handles.
- Escape report content. Keep approvals in the interactive terminal.
- Start docs from a user task. Separate implemented behavior, inference, and proposed design.
- Label measured numbers with corpus, configuration, unit, denominator, and exclusions.
- Label estimates such as tokens (`bytes / 4`) as estimates.

## Don't
- Don't write MCP diagnostics or a startup banner to stdout.
- Don't cut a JSON document to fit a budget. Return `budget_too_small`.
- Don't repeat the text of internal exceptions in errors.
- Don't record questions, paths, source text, or private model inputs in usage records or telemetry.
- Don't show missing information as a negative result, or unknown usage as zero.
- Don't give an MCP tool the power to approve decisions or to change the root, model, or state directory.
- Don't include private code, databases, access tokens, or full agent transcripts in bug reports.

## TBD
- Brand colors and fonts: TBD: confirm with Zachary.
- Accessibility requirements for terminal and report users: TBD: confirm with Zachary.
- Format for diagnostic logs other than stderr errors and usage records: TBD: confirm with Zachary.

## Evidence
Springerstine/BranchLore at commit `513a96d`:
- `README.md`, `AGENTS.md`, `src/cli/main.cpp`, `src/core/contract.cpp`
- `src/mcp/server.cpp`, `src/memory/report.cpp`, `src/memory/stats.cpp`
- `.github/skills/branchlore/references/boundaries.md`
- `.github/skills/bl-cli/SKILL.md`, `.github/skills/bl-mcp/SKILL.md`, `.github/skills/bl-docs/SKILL.md`, `.github/skills/bl-telemetry/SKILL.md`
