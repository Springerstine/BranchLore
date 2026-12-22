---
name: bl-release
description: Decide BranchLore fixture readiness, private pilot readiness or release readiness using native build evidence, evidence integrity and independent quality and cost gates. Does not publish.
---

# Decide readiness by scope

Apply the [boundaries](../branchlore/references/boundaries.md). Name the
target platform, feature set and intended claim before evaluating evidence.

| Decision | Require | If absent |
|---|---|---|
| Local fixture testing | [Build](../bl-build/SKILL.md) and [behavior checks](../bl-verify/SKILL.md) on current code, offline setup and isolated state | Name broken or missing capability |
| Optional retrieval capability | Actual parsed coverage, supplied model inference or device observation as applicable | Restrict claim to observed fallback |
| Private repair pilot | Balanced isolated inputs, usable editor, successful model call, complete usage records, independent reviewer | Calibrate before collecting more attempts |
| Savings or release | Untouched study, independent ratings, [supported outcomes](../bl-evaluation/SKILL.md), reproducible configuration, compatible state upgrade and recovery | Withhold unsupported claim |

Check dependency pins and notices, disabled experiments, operator-only
actions and documentation. Reject a rollback strategy that silently opens a
newer database with an older binary or discards reviewed state. No packaging
of private studies, local databases, source snapshots or weights.

Return **ready for / not demonstrated / blocked by / next evidence** per
target. A readiness report is not authority to publish, tag, push or upload.
