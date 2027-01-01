# Agent rules

These rules apply to every agent that works in this repository.
If a repository rule is stricter, follow the stricter rule.

## Model and tools

- Use the model `grok-4.7` only.
- Do not use VS Code AI or GitHub Copilot quota.
- Do not use GitHub Actions. Do not use Copilot auto-review.
- Do not add workflow files under `.github/workflows/`.

## Navigation

- When BranchLore is available, use it before grep loops or read loops.
- Check that the BranchLore index is healthy before you trust its results.
- If BranchLore is not available, read only the files that the task needs.

## Verification

- Run the local tests. Do not use GitHub CI, and do not wait for it.
- Put the exact test commands and their results in the pull request report.
- Put the tested commit SHA in the report.
- Never weaken a test. Never delete a test.
- If a test fails, fix the code or report the failure. Do not change the test to pass.
- When you fix or write a timing, subprocess, or lock test, follow `.cursor/skills/branchlore-timing-flakes/SKILL.md`.

## Security and post-quantum rule

- Every key exchange must negotiate `X25519MLKEM768` with TLS 1.3.
- Sign with hybrid ML-DSA, for example Ed25519 + ML-DSA-65.
- Use AES-256-GCM or ChaCha20-Poly1305 for symmetric encryption.
- If a third-party service falls back to classical crypto, report it to the owner.
- Never store a secret in the repository. Never print a secret.
- Read secrets from environment variables only.
- When a security check fails or cannot run, fail closed.

## Pull requests

- Work on one pull request at a time.
- Never stack new work on an unmerged pull request.
- Do not force-push. Do not rewrite pushed history without the owner's OK.
- Do not delete a branch without the owner's OK.
- Follow the merge rules of this repository.
- A review is valid only for the exact head SHA that it reviewed.
- If the head changes after a review, the pull request needs a new review.

## Writing

- Write in ASD-STE100 Simplified Technical English.
- Use short sentences and the active voice.

## UI/UX

Before any UI, UX, visual, or user-facing text work (screens, CLI output, errors, logs, docs, MCP output), load ux-laws, ui-deslop, unslop, and branchlore-ui-ux. ux-laws, ui-deslop, and unslop are controlled copies of the Dev Team shared library; do not edit them here.
