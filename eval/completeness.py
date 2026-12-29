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
                  [--out DIR] [--tokenizer PATH]
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PATH_RE = re.compile(
    r"(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+\.[A-Za-z0-9_.-]+"
)


def load_suite(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def grade(evidence: str, facts: list[dict]) -> dict:
    hits = []
    misses = []
    for fact in facts:
        missing = [needle for needle in fact["needles"] if needle not in evidence]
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


def run_without(task: dict, root: Path, tokenizer: Path) -> dict:
    evidence = run_commands(root, task["without"])
    scored = grade(evidence, task["facts"])
    follow = ""
    if not scored["complete"]:
        missing_files = [
            path for path in task.get("followup_files", []) if (root / path).is_file()
        ]
        if missing_files:
            follow = run_commands(root, [["cat", *missing_files]])
            evidence = evidence + follow
            scored = grade(evidence, task["facts"])
    payload = evidence
    return {
        "arm": "WITHOUT",
        "tokens": count_tokens(payload, tokenizer),
        "bytes": len(payload.encode("utf-8")),
        "followup": bool(follow),
        **scored,
        "payload": payload,
    }


def run_with(task: dict, root: Path, mcp: Mcp, tokenizer: Path) -> dict:
    texts = []
    for call in task["with"]:
        texts.append(mcp.call(call["tool"], call["arguments"]))
    evidence = "\n".join(texts)
    scored = grade(evidence, task["facts"])
    follow_parts = []
    if not scored["complete"]:
        cited = cited_files(root, evidence)
        extra = [path for path in task.get("followup_files", []) if path not in cited]
        to_read = cited + extra
        if to_read:
            follow_parts.append(run_commands(root, [["cat", path] for path in to_read]))
            evidence = evidence + "\n" + follow_parts[-1]
            scored = grade(evidence, task["facts"])
    if not scored["complete"]:
        follow_parts.append(run_commands(root, task["without"]))
        evidence = evidence + "\n" + follow_parts[-1]
        scored = grade(evidence, task["facts"])
    payload = evidence
    return {
        "arm": "WITH",
        "tokens": count_tokens(payload, tokenizer),
        "bytes": len(payload.encode("utf-8")),
        "followup": bool(follow_parts),
        "mcp_calls": len(task["with"]),
        **scored,
        "payload": payload,
    }


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", type=Path, default=HERE / "completeness.json")
    parser.add_argument("--repos", type=Path, required=True)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--out", type=Path, default=Path("/tmp/completeness-eval"))
    parser.add_argument(
        "--tokenizer",
        type=Path,
        default=Path("/tmp/eval-tok/node_modules/gpt-tokenizer"),
    )
    parser.add_argument("--state", type=Path, default=Path("/tmp/completeness-state"))
    options = parser.parse_args()

    suite = load_suite(options.suite)
    options.out.mkdir(parents=True, exist_ok=True)
    identity = tokenizer_identity(options.tokenizer)
    if identity.get("encoding") != "o200k_base" or identity.get("version") != "4.1.2":
        raise SystemExit(f"unpinned tokenizer: {identity}")
    results = {
        "suite": suite["name"],
        "frozen_branchlore": suite["frozen_branchlore"],
        "tokenizer": suite["tokenizer"],
        "tokenizer_note": suite["tokenizer_note"],
        "tokenizer_package": identity["package"],
        "tokenizer_version": identity["version"],
        "tokenizer_encoding": identity["encoding"],
        "binary": options.exe,
        "repos": {},
    }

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
                without = run_without(task, root, options.tokenizer)
                with_arm = run_with(task, root, mcp, options.tokenizer)
                for arm in (without, with_arm):
                    payload_path = options.out / f"{task['id']}-{arm['arm']}.txt"
                    payload_path.write_text(arm.pop("payload"), encoding="utf-8")
                    arm["payload_path"] = str(payload_path)
                results["repos"][repo_name][task["kind"]] = {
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


if __name__ == "__main__":
    try:
        main()
    except BrokenPipeError:
        sys.exit(1)
