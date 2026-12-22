---
name: bl-github-docs
description: Create GitHub-native BranchLore documentation including README navigation, CONTRIBUTING guides, wiki drafts, issue forms, pull request templates, changelogs, release notes and GitHub Flavored Markdown.
---

# Write for the GitHub surface

Apply the [boundaries](../branchlore/references/boundaries.md). Choose the
reader and destination first. Inspect existing repository conventions and
avoid creating parallel entry points. A request to write documentation is
not permission to publish, configure a repository, open issues or run CI.

| Destination | Include | Avoid |
|---|---|---|
| [README](../../../README.md) | Purpose, offline prerequisites, one working local query, expected evidence, links to deeper guides | A second copy of the entire API |
| `CONTRIBUTING.md` | Local build, focused tests, fixture isolation, review evidence and conditional skips | Unverified branch, reviewer or CI policies |
| `.github/ISSUE_TEMPLATE/` | Minimal reproduction, expected and observed behavior, platform, build options and sanitized errors | Required private repository dumps or database uploads |
| `.github/pull_request_template.md` | User-visible change, test evidence, state compatibility, documentation and unanswered risks | Prechecked claims that tests passed |
| Changelog or release draft | Actual changes since a verified baseline, migration steps, limitations and known gaps | Invented tags, release dates, performance or supported platforms |
| Wiki or Pages draft | Audience, navigation and canonical source links appropriate to that destination | Assuming repository-relative paths resolve in a separate wiki |

1. Update just the requested surface. Use stable headings, descriptive
   relative links, fenced code with language tags and accessible text
   equivalents for [diagrams](../bl-docs/SKILL.md#diagram-delivery).
2. For issue forms use YAML with `name`, `description` and `body`. Give
   interactive fields unique IDs, labels and appropriate required flags.
   Separate form configuration from Markdown issue templates. Ask for
   sanitized synthetic examples, not source, credentials or full transcripts.
3. Validate local links and fragments from the destination directory,
   including case and spaces. Parse YAML if applicable. Check examples on
   an inert fixture. Inspect a local preview when available. Do not invent
   GitHub URLs, badges or successful workflow runs.

Return the authored content or changed paths, intended surface, evidence
checked and any remaining hosted-preview requirement. Never publish as part
of this workflow.
