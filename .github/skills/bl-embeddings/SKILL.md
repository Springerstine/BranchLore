---
name: bl-embeddings
description: Work on BranchLore llama.cpp embedding inference, GGUF validation, pooling, vector fingerprints, semantic recall, CPU versus Metal and lexical fallback.
---

# Separate availability from inference

Apply the [boundaries](../branchlore/references/boundaries.md). Inspect
[embeddings.cpp](../../../src/adapters/embeddings.cpp) and
[the model test](../../../tests/first_slice.py). A coding model served by a
pilot host is not a compatible embedding model.

1. Exercise missing and malformed files before testing a supplied trusted
   local GGUF. Check bounded rejection, `lexical_only`, reason, remediation
   and continued exact search. Do not fetch weights.
2. Trace query instruction versus document text, tokenization, EOS, pooling,
   dimensionality and normalization. Any incompatible change must prevent
   reuse of existing vectors. Check a reopen with the same configuration.
3. With an authorized model, run the conditional test and verify it was not
   skipped. Compare paraphrase ranks to a lexical control and inspect stored
   norms. Distinguish requested GPU layers from observed device execution.

```sh
python3 tests/first_slice.py build/repomem Slice.test_missing_and_invalid_models
```

For the second run place `--model /absolute/local/model.gguf` immediately
after the executable argument and select `Slice.test_real_model`. Report
actual mode, fixture result, vector compatibility and any untested backend.
