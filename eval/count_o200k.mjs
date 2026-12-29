#!/usr/bin/env node
// Count tokens with gpt-tokenizer 4.1.2 encoding o200k_base.
// This is not Grok's tokenizer. cl100k_base and other encodings are refused.
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const PINNED_PACKAGE = "gpt-tokenizer";
const PINNED_VERSION = "4.1.2";
const PINNED_ENCODING = "o200k_base";
// XMLHttpRequest is 3 tokens in o200k_base and 2 in cl100k_base.
const FINGERPRINT = "XMLHttpRequest";
const FINGERPRINT_O200K = 3;

const require = createRequire(import.meta.url);
const here = dirname(fileURLToPath(import.meta.url));
const lockPath = join(here, "tokenizer", "package-lock.json");

function lockedVersion() {
  const lock = JSON.parse(readFileSync(lockPath, "utf8"));
  const entry = lock.packages?.["node_modules/gpt-tokenizer"];
  if (!entry || entry.version !== PINNED_VERSION || !entry.integrity) {
    throw new Error(
      `eval/tokenizer/package-lock.json must pin ${PINNED_PACKAGE} ${PINNED_VERSION} with integrity`,
    );
  }
  return entry.version;
}

function loadPinned(candidate) {
  const pkgPath = candidate.endsWith("package.json")
    ? candidate
    : join(candidate, "package.json");
  const pkg = require(pkgPath);
  const expected = lockedVersion();
  if (pkg.name !== PINNED_PACKAGE || pkg.version !== expected) {
    throw new Error(
      `Need ${PINNED_PACKAGE} ${expected} from the lockfile, found ${pkg.name || "unknown"} ${pkg.version || "unknown"} at ${candidate}`,
    );
  }
  const root = dirname(pkgPath);
  let encoding;
  try {
    encoding = require(join(root, "esm/encoding/o200k_base.js"));
  } catch {
    encoding = require(join(root, "cjs/encoding/o200k_base.js"));
  }
  if (!encoding || typeof encoding.encode !== "function") {
    throw new Error(`gpt-tokenizer ${PINNED_VERSION} o200k_base encode() is required`);
  }
  const fingerprint = encoding.encode(FINGERPRINT).length;
  if (fingerprint !== FINGERPRINT_O200K) {
    throw new Error(
      `Loaded encoding is not o200k_base: ${FINGERPRINT} counted ${fingerprint}, expected ${FINGERPRINT_O200K}`,
    );
  }
  return { encoding, version: pkg.version, path: root };
}

const configured = process.env.GPT_TOKENIZER_PATH;
if (!configured) {
  process.stderr.write(
    `GPT_TOKENIZER_PATH must point at the lockfile install of ${PINNED_PACKAGE} ${PINNED_VERSION}.\n`,
  );
  process.exit(2);
}

let loaded;
try {
  loaded = loadPinned(configured);
} catch (error) {
  process.stderr.write(
    `Configured tokenizer path failed: ${configured}\n` +
      String(error.message || error) +
      "\n",
  );
  process.exit(2);
}

function count(text) {
  const first = loaded.encoding.encode(text).length;
  const second = loaded.encoding.encode(text).length;
  if (first !== second) {
    throw new Error(`o200k_base counts drifted for identical bytes: ${first} then ${second}`);
  }
  return first;
}

const args = process.argv.slice(2);
if (args[0] === "--identity") {
  process.stdout.write(
    JSON.stringify({
      package: PINNED_PACKAGE,
      version: loaded.version,
      encoding: PINNED_ENCODING,
      path: loaded.path,
    }) + "\n",
  );
} else if (args.length === 0) {
  const text = readFileSync(0, "utf8");
  process.stdout.write(String(count(text)) + "\n");
} else {
  const out = {
    tokenizer: `${PINNED_PACKAGE} ${loaded.version} ${PINNED_ENCODING}`,
    tokenizer_package: PINNED_PACKAGE,
    tokenizer_version: loaded.version,
    tokenizer_encoding: PINNED_ENCODING,
    files: {},
  };
  for (const p of args) {
    const buf = readFileSync(p);
    const text = buf.toString("utf8");
    out.files[p] = { bytes: buf.length, tokens: count(text) };
  }
  process.stdout.write(JSON.stringify(out) + "\n");
}
