#!/usr/bin/env python3
"""Frozen completeness eval: tokens to a fully correct fact checklist.

Arms:
  WITHOUT  grep/cat/ls only, using the frozen command list.
  WITH     BranchLore MCP first, then frozen follow-up reads if the
           checklist is still incomplete.

Tokens are gpt-tokenizer 4.1.2 o200k_base counts of every counted payload.
This is not Grok's tokenizer. Completeness is hits / checklist size, unrounded.

usage:
  completeness.py --suite eval/completeness.json --repos DIR --exe PATH
                  [--out DIR] [--tokenizer PATH] [--install-tokenizer]
                  [--strict-cheaper]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PATH_RE = re.compile(
    r"(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+\.[A-Za-z0-9_.-]+"
)


def load_suite(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def _json_strings(value) -> list[str]:
    found = []
    stack = [value]
    while stack:
        item = stack.pop()
        if isinstance(item, str):
            found.append(item)
        elif isinstance(item, dict):
            stack.extend(item.values())
        elif isinstance(item, list):
            stack.extend(item)
    return found


def decoded_evidence(evidence: str) -> str:
    """Raw text plus decoded JSON string values from each JSON object or line."""
    parts = [evidence]
    candidates = [evidence]
    candidates.extend(line for line in evidence.splitlines() if line.strip())
    seen = set()
    for candidate in candidates:
        text = candidate.strip()
        if not text or text in seen:
            continue
        seen.add(text)
        try:
            parsed = json.loads(text)
        except json.JSONDecodeError:
            start = text.find("{")
            end = text.rfind("}")
            if start < 0 or end <= start:
                continue
            try:
                parsed = json.loads(text[start : end + 1])
            except json.JSONDecodeError:
                continue
        parts.extend(_json_strings(parsed))
    return "\n".join(parts)


def grade_raw(evidence: str, facts: list[dict]) -> dict:
    # MCP JSON stores " as \". Unescape tool output before matching, or a
    # correct row misses and the harness falls back to whole-file reads.
    haystack = decoded_evidence(evidence)
    hits = []
    misses = []
    for fact in facts:
        missing = [needle for needle in fact["needles"] if needle not in haystack]
        row = {"id": fact["id"], "needles": fact["needles"], "missing": missing}
        if missing:
            misses.append(row)
        else:
            hits.append(row)
    total = len(facts)
    hit = len(hits)
    return {
        "hits": hit,
        "total": total,
        "completeness": f"{hit}/{total}",
        "complete": hit == total,
        "missed": misses,
        "found": [row["id"] for row in hits],
    }


def grade(evidence: str, facts: list[dict]) -> dict:
    haystack = decoded_evidence(evidence)
    hits = []
    misses = []
    for fact in facts:
        missing = [needle for needle in fact["needles"] if needle not in haystack]
        row = {"id": fact["id"], "needles": fact["needles"], "missing": missing}
        if missing:
            misses.append(row)
        else:
            hits.append(row)
    total = len(facts)
    hit = len(hits)
    return {
        "hits": hit,
        "total": total,
        "completeness": f"{hit}/{total}",
        "complete": hit == total,
        "missed": misses,
        "found": [row["id"] for row in hits],
    }


LOCKFILE = HERE / "tokenizer" / "package-lock.json"
PACKAGE_JSON = HERE / "tokenizer" / "package.json"
PINNED_PACKAGE = "gpt-tokenizer"
PINNED_VERSION = "4.1.2"


def npm_command() -> list[str]:
    node = shutil.which("node") or "/exec-daemon/node"
    for cli in (
        Path("/exec-daemon/lib/node_modules/npm/bin/npm-cli.js"),
        Path("/usr/lib/node_modules/npm/bin/npm-cli.js"),
        Path("/usr/local/lib/node_modules/npm/bin/npm-cli.js"),
    ):
        if cli.exists():
            return [node, str(cli)]
    npm = shutil.which("npm")
    if npm:
        return [npm]
    raise RuntimeError("npm is required to install the locked tokenizer")


def locked_tokenizer() -> dict:
    lock = json.loads(LOCKFILE.read_text(encoding="utf-8"))
    entry = lock.get("packages", {}).get("node_modules/gpt-tokenizer") or {}
    if entry.get("version") != PINNED_VERSION or not entry.get("integrity"):
        raise RuntimeError(
            f"{LOCKFILE} must pin {PINNED_PACKAGE} {PINNED_VERSION} with integrity"
        )
    return entry


def verify_installed_tokenizer(tokenizer: Path) -> None:
    locked = locked_tokenizer()
    pkg_path = tokenizer / "package.json" if tokenizer.is_dir() else tokenizer
    pkg = json.loads(pkg_path.read_text(encoding="utf-8"))
    if pkg.get("name") != PINNED_PACKAGE or pkg.get("version") != locked["version"]:
        raise RuntimeError(
            f"installed tokenizer {pkg.get('name')} {pkg.get('version')} "
            f"does not match lockfile {locked['version']}"
        )


def npm_cache_present() -> bool:
    proc = subprocess.run(
        [*npm_command(), "config", "get", "cache"],
        capture_output=True,
        text=True,
        check=False,
    )
    cache = Path((proc.stdout or "").strip())
    if not cache.is_dir():
        return False
    try:
        next(cache.iterdir())
    except StopIteration:
        return False
    return True


def install_locked_tokenizer() -> tuple[Path, Path]:
    locked_tokenizer()
    dest = Path(tempfile.mkdtemp(prefix="branchlore-eval-tok-"))
    os.chmod(dest, stat.S_IRWXU)
    try:
        shutil.copy2(PACKAGE_JSON, dest / "package.json")
        shutil.copy2(LOCKFILE, dest / "package-lock.json")
        command = [*npm_command(), "ci", "--ignore-scripts", "--no-audit", "--no-fund"]
        if npm_cache_present():
            command.append("--offline")
        proc = subprocess.run(
            command,
            cwd=dest,
            capture_output=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.decode("utf-8", "replace") or proc.stdout.decode("utf-8", "replace"))
        tokenizer = dest / "node_modules" / PINNED_PACKAGE
        verify_installed_tokenizer(tokenizer)
        return tokenizer, dest
    except Exception:
        shutil.rmtree(dest, ignore_errors=True)
        raise


def resolve_tokenizer(explicit: Path | None, install: bool) -> tuple[Path | None, Path | None]:
    if explicit is not None:
        verify_installed_tokenizer(explicit)
        return explicit, None
    env = os.environ.get("GPT_TOKENIZER_PATH")
    if env:
        path = Path(env)
        verify_installed_tokenizer(path)
        return path, None
    if install:
        tokenizer, private = install_locked_tokenizer()
        return tokenizer, private
    return None, None


def tokenizer_env(tokenizer: Path) -> dict:
    return {**os.environ, "GPT_TOKENIZER_PATH": str(tokenizer)}


def tokenizer_identity(tokenizer: Path) -> dict:
    proc = subprocess.run(
        ["node", str(HERE / "count_o200k.mjs"), "--identity"],
        capture_output=True,
        env=tokenizer_env(tokenizer),
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.decode("utf-8", "replace"))
    return json.loads(proc.stdout.decode("utf-8"))


def count_tokens(text: str, tokenizer: Path) -> int:
    proc = subprocess.run(
        ["node", str(HERE / "count_o200k.mjs")],
        input=text.encode("utf-8"),
        capture_output=True,
        env=tokenizer_env(tokenizer),
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.decode("utf-8", "replace"))
    first = int(proc.stdout.decode("utf-8").strip())
    again = subprocess.run(
        ["node", str(HERE / "count_o200k.mjs")],
        input=text.encode("utf-8"),
        capture_output=True,
        env=tokenizer_env(tokenizer),
        check=False,
    )
    if again.returncode != 0:
        raise RuntimeError(again.stderr.decode("utf-8", "replace"))
    second = int(again.stdout.decode("utf-8").strip())
    if first != second:
        raise RuntimeError(
            f"token counts drifted for identical bytes: {first} then {second}"
        )
    return first


def run_commands(root: Path, commands: list[list[str]]) -> str:
    parts = []
    for argv in commands:
        proc = subprocess.run(argv, cwd=root, capture_output=True)
        stdout = proc.stdout.decode("utf-8", "replace")
        stderr = proc.stderr.decode("utf-8", "replace")
        parts.append(f"$ {' '.join(argv)}\n{stdout}{stderr}")
    return "".join(parts)


class Mcp:
    def __init__(self, exe: str, root: str, state: str):
        env = os.environ.copy()
        env.setdefault("BRANCHLORE_GRAMMARS", "/opt/branchlore/build-deps/grammars")
        self.proc = subprocess.Popen(
            [exe, "mcp", "--root", root, "--state-dir", state],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
        )
        self.next_id = 1
        self._send(
            {
                "jsonrpc": "2.0",
                "id": 0,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-06-18",
                    "capabilities": {},
                    "clientInfo": {"name": "completeness-eval", "version": "1"},
                },
            }
        )
        self._read()
        self._send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def _send(self, obj: dict) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(json.dumps(obj) + "\n")
        self.proc.stdin.flush()

    def _read(self) -> dict:
        assert self.proc.stdout is not None
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise RuntimeError(f"MCP server closed stdout: {err}")
        return json.loads(line)

    def call(self, name: str, arguments: dict) -> str:
        req_id = self.next_id
        self.next_id += 1
        self._send(
            {
                "jsonrpc": "2.0",
                "id": req_id,
                "method": "tools/call",
                "params": {"name": name, "arguments": arguments},
            }
        )
        reply = self._read()
        if "result" in reply:
            content = reply["result"].get("content") or []
            if content:
                return content[0].get("text") or ""
            return ""
        return json.dumps(reply.get("error", reply))

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.terminate()
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def cited_files(root: Path, text: str) -> list[str]:
    found = []
    seen = set()
    for match in PATH_RE.findall(text):
        rel = match.lstrip("./")
        if rel in seen:
            continue
        if (root / rel).is_file():
            seen.add(rel)
            found.append(rel)
    return found


def verify_repo(root: Path, commit: str) -> None:
    head = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.strip()
    if head != commit:
        raise SystemExit(f"{root} is at {head}, not {commit}")


def index_repo(exe: str, root: Path, state: Path) -> None:
    state.mkdir(parents=True, exist_ok=True)
    os.chmod(state, 0o700)
    env = os.environ.copy()
    env.setdefault("BRANCHLORE_GRAMMARS", "/opt/branchlore/build-deps/grammars")
    subprocess.run(
        [exe, "index", "--root", str(root), "--state-dir", str(state)],
        check=True,
        capture_output=True,
        env=env,
    )


def maybe_count_tokens(text: str, tokenizer: Path | None) -> int | None:
    if tokenizer is None:
        return None
    return count_tokens(text, tokenizer)


def run_without(task: dict, root: Path, tokenizer: Path | None, grader=grade) -> dict:
    evidence = run_commands(root, task["without"])
    scored = grader(evidence, task["facts"])
    follow = ""
    if not scored["complete"]:
        missing_files = [
            path for path in task.get("followup_files", []) if (root / path).is_file()
        ]
        if missing_files:
            follow = run_commands(root, [["cat", *missing_files]])
            evidence = evidence + follow
            scored = grader(evidence, task["facts"])
    payload = evidence
    return {
        "arm": "WITHOUT",
        "tokens": maybe_count_tokens(payload, tokenizer),
        "bytes": len(payload.encode("utf-8")),
        "payload_sha256": hashlib.sha256(payload.encode("utf-8")).hexdigest(),
        "followup": bool(follow),
        **scored,
        "payload": payload,
    }


def run_with(task: dict, root: Path, mcp: Mcp, tokenizer: Path | None, grader=grade) -> dict:
    texts = []
    for call in task["with"]:
        texts.append(mcp.call(call["tool"], call["arguments"]))
    evidence = "\n".join(texts)
    mcp_bytes = len(evidence.encode("utf-8"))
    scored = grader(evidence, task["facts"])
    follow_parts = []
    if not scored["complete"]:
        cited = cited_files(root, evidence)
        extra = [path for path in task.get("followup_files", []) if path not in cited]
        to_read = cited + extra
        if to_read:
            follow_parts.append(run_commands(root, [["cat", path] for path in to_read]))
            evidence = evidence + "\n" + follow_parts[-1]
            scored = grader(evidence, task["facts"])
    if not scored["complete"]:
        follow_parts.append(run_commands(root, task["without"]))
        evidence = evidence + "\n" + follow_parts[-1]
        scored = grader(evidence, task["facts"])
    payload = evidence
    return {
        "arm": "WITH",
        "tokens": maybe_count_tokens(payload, tokenizer),
        "bytes": len(payload.encode("utf-8")),
        "payload_sha256": hashlib.sha256(payload.encode("utf-8")).hexdigest(),
        "followup": bool(follow_parts),
        "mcp_bytes": mcp_bytes,
        "mcp_calls": len(task["with"]),
        **scored,
        "payload": payload,
    }


def counted_task_rows(results: dict) -> list[dict]:
    """Return result rows keyed by task id."""
    rows = []
    for repo in (results.get("repos") or {}).values():
        if not isinstance(repo, dict):
            continue
        for row in repo.values():
            if isinstance(row, dict):
                rows.append(row)
    return rows


def strict_cheaper_failures(results: dict, suite: dict | None = None) -> list[str]:
    """Return tasks that are incomplete or not strictly cheaper WITH than WITHOUT."""
    failures = []
    repos = results.get("repos") or {}
    if not repos:
        failures.append("empty repos")
        return failures
    rows = counted_task_rows(results)
    if not rows:
        failures.append("empty task rows")
        return failures
    expected = None
    if suite is not None:
        expected = len(suite.get("tasks") or [])
    elif results.get("suite_task_count") is not None:
        expected = int(results["suite_task_count"])
    if expected is not None and len(rows) != expected:
        failures.append(f"task count {len(rows)} != suite {expected}")
    seen = set()
    for row in rows:
        task_id = row.get("id", "unknown")
        if task_id in seen:
            failures.append(f"{task_id} duplicate")
            continue
        seen.add(task_id)
        without = row.get("WITHOUT") or {}
        with_arm = row.get("WITH") or {}
        if not without.get("complete") or not with_arm.get("complete"):
            failures.append(f"{task_id} incomplete")
            continue
        with_tokens = with_arm.get("tokens")
        without_tokens = without.get("tokens")
        if with_tokens is None or without_tokens is None:
            failures.append(f"{task_id} missing tokens")
        elif with_tokens >= without_tokens:
            failures.append(
                f"{task_id} WITH {with_tokens} >= WITHOUT {without_tokens}"
            )
    if suite is not None:
        wanted = {task["id"] for task in suite.get("tasks") or []}
        missing = sorted(wanted - seen)
        extra = sorted(seen - wanted)
        for task_id in missing:
            failures.append(f"{task_id} missing")
        for task_id in extra:
            failures.append(f"{task_id} unexpected")
    return failures


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", type=Path, default=HERE / "completeness.json")
    parser.add_argument("--repos", type=Path, required=True)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--out", type=Path, default=Path("/tmp/completeness-eval"))
    parser.add_argument(
        "--tokenizer",
        type=Path,
        default=None,
        help="Installed gpt-tokenizer directory. Default: skip token counts unless GPT_TOKENIZER_PATH is set.",
    )
    parser.add_argument(
        "--install-tokenizer",
        action="store_true",
        help="Install the lockfile tokenizer into a private temp dir. Uses npm ci --offline when a cache is present.",
    )
    parser.add_argument("--state", type=Path, default=Path("/tmp/completeness-state"))
    parser.add_argument(
        "--grader",
        choices=("json", "raw"),
        default="json",
        help="json and raw both decode MCP JSON string values before matching.",
    )
    parser.add_argument(
        "--strict-cheaper",
        action="store_true",
        help="Exit non-zero unless every task is complete and WITH tokens are strictly below WITHOUT.",
    )
    options = parser.parse_args()
    grader = grade if options.grader == "json" else grade_raw

    suite = load_suite(options.suite)
    options.out.mkdir(parents=True, exist_ok=True)
    private_tokenizer_dir = None
    try:
        options.tokenizer, private_tokenizer_dir = resolve_tokenizer(
            options.tokenizer, options.install_tokenizer
        )
        locked = locked_tokenizer()
        results = {
            "suite": suite["name"],
            "frozen_branchlore": suite["frozen_branchlore"],
            "tokenizer": suite["tokenizer"],
            "tokenizer_note": suite["tokenizer_note"],
            "tokenizer_lock_integrity": locked["integrity"],
            "binary": options.exe,
            "suite_task_count": len(suite["tasks"]),
            "repos": {},
        }
        if options.tokenizer is None:
            print(
                "tokenizer dir absent; skipping token-count step. "
                "Pass --install-tokenizer or --tokenizer, or set GPT_TOKENIZER_PATH.",
                flush=True,
            )
            results["tokenizer_skipped"] = True
        else:
            identity = tokenizer_identity(options.tokenizer)
            if identity.get("encoding") != "o200k_base" or identity.get("version") != "4.1.2":
                raise SystemExit(f"unpinned tokenizer: {identity}")
            results["tokenizer_package"] = identity["package"]
            results["tokenizer_version"] = identity["version"]
            results["tokenizer_encoding"] = identity["encoding"]
            results["tokenizer_skipped"] = False

        for repo_name, repo in suite["repos"].items():
            root = options.repos / repo_name
            verify_repo(root, repo["commit"])
            state = options.state / repo_name
            index_repo(options.exe, root, state)
            mcp = Mcp(options.exe, str(root), str(state))
            results["repos"][repo_name] = {}
            try:
                for task in suite["tasks"]:
                    if task["repo"] != repo_name:
                        continue
                    without = run_without(task, root, options.tokenizer, grader)
                    with_arm = run_with(task, root, mcp, options.tokenizer, grader)
                    for arm in (without, with_arm):
                        payload_path = options.out / f"{task['id']}-{arm['arm']}.txt"
                        payload = arm.pop("payload")
                        payload_path.write_text(payload, encoding="utf-8")
                        arm["payload_path"] = str(payload_path)
                        arm["payload_sha256"] = hashlib.sha256(payload_path.read_bytes()).hexdigest()
                    results["repos"][repo_name][task["id"]] = {
                        "id": task["id"],
                        "WITHOUT": without,
                        "WITH": with_arm,
                    }
                    print(
                        task["id"],
                        "WITHOUT",
                        without["completeness"],
                        without["tokens"],
                        "WITH",
                        with_arm["completeness"],
                        with_arm["tokens"],
                        flush=True,
                    )
            finally:
                mcp.close()

        out_json = options.out / "results.json"
        out_json.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
        print("wrote", out_json)
        if options.strict_cheaper:
            failures = strict_cheaper_failures(results, suite)
            if failures:
                for item in failures:
                    print(item, file=sys.stderr)
                raise SystemExit(1)
    finally:
        if private_tokenizer_dir is not None:
            shutil.rmtree(private_tokenizer_dir, ignore_errors=True)


if __name__ == "__main__":
    try:
        main()
    except BrokenPipeError:
        sys.exit(1)
