---
name: bl-skills
description: Maintain the BranchLore skill catalog, test skill routing, detect broken references and update discipline workflows as product behavior changes.
---

# Maintain a small, testable workflow

Apply the [boundaries](../branchlore/references/boundaries.md). For a confirmed
mistake use [skill evolution](../bl-skill-evolution/SKILL.md) to correct the
owner. Use this workflow for catalog structure and discovery.

1. Give each workflow one distinct trigger and output. Route by user intent
   in [the workbench](../branchlore/SKILL.md). Link to the canonical source
   or test instead of repeating implementation details. Keep private pilot
   artifacts out of the dependency graph.
2. For this suite use folder-matching lowercase names and two plain,
   single-line YAML fields, `name` and `description`. Keep bodies on demand;
   do not install global rules, tools or automatic side effects.
3. Keep the shared guidance reachable from direct specialist invocations.
   Require an actual Markdown link to the intended file, not a path mentioned
   in prose. When changing the checker, break a link in memory and confirm
   detection; changing only the link label must still pass.

   ```sh
   python3 -B .github/skills/bl-skills/scripts/check.py
   python3 -B .github/skills/bl-skills/scripts/test_check.py
   ```

4. Test one natural request and one near miss in fresh local sessions when
   supported. For example, "Why did the host never call context?" should
   lead to tool fit; "Why did ping stop after cancellation?" to protocol.
   Verify the resulting action and evidence, not an agent's self-description.
   Structural validation alone cannot verify a host's routing.

For a behavioral comparison use neutral prompts, equivalent starting context,
anonymous outputs and independent judgment. Report structural results,
observed behavior and unresolved host limitations separately.
