---
name: bl-tool-fit
description: Diagnose low BranchLore tool adoption, invalid model-generated MCP calls, tool schema overhead, edit failures, retry loops and agent turn exhaustion.
---

# Separate discovery from retrieval

Apply the [boundaries](../branchlore/references/boundaries.md). The repair
pilot exposed a specific trap: manually valid requests returned citations,
but the model made no successful retrieval. Do not tune ranking from that result.

1. On a disposable registry copy, drive [the known request](../bl-consult/SKILL.md)
   directly, through the host, then through the model with an ordinary user
   question. Keep `propose` out of a retrieval-only host. Check what schemas
   reached the model, not merely what the server advertises.
2. Record attempts exposed -> attempted retrieval -> valid calls -> successful
   packets -> relevant lines -> accepted edits. Record tool errors separately
   from no calls, malformed JSON, client truncation and exhausted turns.
   Missing event details mean unknown cause, not a proven schema defect.
3. Test one intervention at a time. Compare a concise host-side query adapter
   supplying a fixed nested budget against native schema; preserve validation.
   Independently test reading exact untrimmed text before unique replacement.
   Never allow approximate writes. Apply editor improvements to both arms.
4. Include an ordinary easy task where not calling BranchLore is reasonable.
   Count added schema tokens, failed calls and retries. Keep all attempts.

Return stage counts, first observed failure and the next single-variable
test. Require successful model-driven retrieval and a viable baseline edit
on disposable inputs before expanding a private study.
