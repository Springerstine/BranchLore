---
name: bl-tdd
description: Use test-driven development (TDD) for BranchLore features, bug fixes and testable contract changes. Drive one behavior at a time through red, green and refactor. Characterize existing behavior before restructuring it.
---

# Let one observable behavior drive the next change

Apply the [boundaries](../branchlore/references/boundaries.md) once. Work
with the owning specialist for the contract and [bl-verify](../bl-verify/SKILL.md)
for the test harness. Do not restart this loop when following those links.

## Does observable behavior need to change?

**No, this is a refactor: green -> refactor -> green.** Start by running
existing tests. If coverage is missing, add a characterization test that
passes on the original code. Make the structural change, then rerun the
same tests. Stop here; do not create a failing test. For example, "Extract
a ranking helper without changing output" starts with a passing check of
the current result order and ties.

**No executable contract:** for prose, read-only investigation, subjective
judgment or exploration use a walkthrough, evidence or disposable probe.
For variable speed, ranking quality or model results use matched measurements
and a predeclared criterion, not a flaky timing assertion.

**Yes, a feature or bug fix:** use the cycle below for one deterministic
behavior at a time, including CLI, MCP, migrations, scorers and validators.
Separate any unrelated restructuring into its own green-to-green step.

## Changed behavior only: red -> green -> refactor

1. **Specify one example.** State the starting state, action, expected
   outcome and a nearby case that must still work. Derive the expectation
   from the requirement, not from the current implementation. Choose the
   smallest existing test harness that crosses the relevant boundary.
2. **Red, before implementation.** Add or select one test and run it against
   the unchanged behavior. Rebuild the baseline first if the binary is stale.
   Confirm the failure demonstrates the missing behavior. A broken fixture,
   wrong selector, missing dependency, unrelated crash or skip is not red.
   If it passes, check the preconditions and assertion. If the requirement
   is already met, stop rather than changing working code. If blocked, name
   the missing evidence; never claim an unobserved failure.
3. **Green.** Make the smallest general change that meets the contract.
   Rebuild changed native code. Rerun the same test unchanged and its
   control. Never weaken the assertion, special-case fixture values, or
   change frozen expectations to obtain a pass.
4. **Refactor only while green.** Simplify duplication or clarify ownership
   where useful. Rerun the focused tests after each change, then the affected
   suite. Add another case only for a distinct requirement or failure mode.
   Keep each cycle independently verifiable.

## BranchLore example

For a stale-handle regression, capture a handle on a disposable source,
confirm it expands, change the file and query again, then restore the bytes.
The original handle must return `stale_handle` with no evidence even when
the snapshot matches again. A fresh handle must work. Compare behavior, not
random ID strings. Start with the [existing cases](../../../tests/first_slice.py):

```sh
python3 tests/first_slice.py build/repomem Slice.test_file_only Slice.test_git
```

If these pass but the report involves a different transition, reproduce
that transition rather than duplicating these tests. For a packet budget
compare serialized UTF-8 bytes, not character counts. For a checker, remove
one required link in memory and keep a relabeled valid link as the control.

Report the **observed failure, smallest fix, passing checks and remaining
gaps**. Label characterization or test-after work honestly. An intentional
red is not itself a workflow defect.
