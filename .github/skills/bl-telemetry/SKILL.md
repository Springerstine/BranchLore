---
name: bl-telemetry
description: Reconcile local Inspect AI, Ollama or host usage for BranchLore attempts, failed calls, cached input, generation tokens, timing and matched prefix/KV studies.
---

# Account for every request once

Apply the [boundaries](../branchlore/references/boundaries.md). Use only
authorized local, content-minimized measurements. File export alone does not
make inference local. Never print private model inputs or tool arguments.

1. Preflight a success, budget refusal and corrected retry. Expect three
   tool invocations, one failed. Count actual results by invocation, not
   assistant messages. Track model requests separately. A request rejected
   before dispatch is not an executed tool.
2. Reconcile each provider total against output plus full prompt. For
   example 350 fresh + 566 cached + 64 output = 980. If input already says
   916, do not add 566 again. Include schemas and retries. Extra generation
   must not duplicate output. Unknown usage is not zero; stop cost scoring.
3. Sum events to attempts and attempts to variants. Match to the planned
   schedule, including failures. Keep elapsed and human review time separate.
4. For prefix measurements match project, task, seed, model, tokenizer,
   format and span-set digest. Require all three orderings under both cold
   and warm conditions per unit. Inspect reused tokens, prefill and first
   token latency together with quality. A new conversation is not proof
   of a cold model cache.

Use [the scorer](../../../eval/compare.py) with `--prefix FILE.jsonl` only
for real matched host records. Return reconciliation errors, denominators
and what the host could not measure. MCP bytes alone cannot prove reuse.
