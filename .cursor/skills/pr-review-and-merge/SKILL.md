---
name: pr-review-and-merge
description: Use when you start, update, review, or merge a pull request. Covers one-PR-at-a-time discipline, review routing, exact-head reviews, and repository merge rules.
---

# Pull request review and merge

## Start

1. Start from the current default branch.
2. Check for open pull requests in the repository.
3. If an earlier pull request is not merged, do not start new work on top of it.
4. Never stack a new pull request on an unmerged pull request.

## Review routing

- Send changes that touch auth, logins, network exposure, secrets, or untrusted input and parsing to Dev Security.
- Send changes to an interface, a module boundary, or an ADR to Dev Architect.
- A docs-only pull request goes to Dev Security alone. An ADR or architecture document goes to Dev Architect.
- Dev Tech Lead checks small, low-risk pull requests.
- Batch fixes into one commit per review round.

## Exact head

- A review is valid only for the exact head SHA that it reviewed.
- If the head changes after a review, ask for a new review of the changed lines.

## Merge rules

- Do not merge until the required reviews pass on the exact head SHA.
- BranchLore and woodbetween: merge only with Zachary Springer's explicit OK.
- Meldilorn, Perelandra, and Hobbies: merge after the required reviews pass on the exact head SHA.
- Compass Meridian: CM CTO owns the merge. No merge without Zachary Springer's OK through CM CTO.
- Any other repository: ask Dev Tech Lead for the merge rule before you merge.
- Do not force-push. Do not rewrite pushed history. Do not delete a branch without the owner's OK.
- Do not use or wait for GitHub CI as a merge gate.
