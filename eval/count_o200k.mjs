#!/usr/bin/env node
// Count tokens with gpt-tokenizer encoding o200k_base.
// This is not Grok's tokenizer.
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";

const require = createRequire(import.meta.url);
const candidates = [
  process.env.GPT_TOKENIZER_PATH,
  "/tmp/eval-tok/node_modules/gpt-tokenizer",
  "gpt-tokenizer",
].filter(Boolean);

let o200k;
let loadedFrom;
for (const candidate of candidates) {
  try {
    o200k = require(`${candidate}/esm/encoding/o200k_base`);
    loadedFrom = candidate;
    break;
  } catch {
    try {
      o200k = require(candidate).o200k_base ?? require(candidate);
      loadedFrom = candidate;
      break;
    } catch {
      // Try the next candidate.
    }
  }
}
if (!o200k || typeof o200k.encode !== "function") {
  process.stderr.write(
    "gpt-tokenizer o200k_base is required. Install gpt-tokenizer 4.1.2 and set GPT_TOKENIZER_PATH.\n",
  );
  process.exit(2);
}

const paths = process.argv.slice(2);
if (paths.length === 0) {
  const text = readFileSync(0, "utf8");
  process.stdout.write(String(o200k.encode(text).length) + "\n");
} else {
  const out = { tokenizer: "gpt-tokenizer o200k_base", loaded_from: loadedFrom, files: {} };
  for (const p of paths) {
    const buf = readFileSync(p);
    const text = buf.toString("utf8");
    out.files[p] = { bytes: buf.length, tokens: o200k.encode(text).length };
  }
  process.stdout.write(JSON.stringify(out) + "\n");
}
