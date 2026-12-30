---
name: local-test-and-handoff
description: Use before you open or update a pull request, and when you hand work back. Run the repository's local checks and report exact commands and results.
---

# Local test and handoff

## When to use

- Use this skill before you push a commit for review.
- Use it when you write a pull request report or a handoff.

## Fresh environment check

1. Record the toolchain versions that the repository requires.
2. Record the installed dependency versions.
3. If BranchLore is part of the environment, record its version and index health.
4. Report any missing tool. Do not hide it.

## Local checks

1. Find the repository's local commands in `AGENTS.md`, `README.md`, `CONTRIBUTING.md`, or the `Makefile`.
2. Run the build, the format check, the lint, the tests, and the secret scan that the repository defines.
3. Do not use GitHub Actions. Do not wait for GitHub CI.
4. Never weaken a test. Never delete a test. Never skip a failing test without a report.

## Report

Put these items in the pull request report:

- The tested commit SHA.
- Each command that you ran, exactly as you ran it.
- The result of each command: pass, fail, or not run, with the reason.
- Any check that you could not run, and why.

## Rules

- If a check fails, do not claim that the work is done.
- Do not print secrets in the report.
