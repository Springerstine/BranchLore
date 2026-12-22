"""Local, scripted BranchLore regression checks; not an agent or repair study."""

import argparse
from contextlib import contextmanager
import json
import math
from pathlib import Path
import select
import statistics
import subprocess
import tempfile
import time

from exact_edit import replace_exact


REPO = Path(__file__).resolve().parents[1]
TASKS = {"ambiguous_match": "eval/exact_edit.py", "invalid_tool": "src/mcp/server.cpp",
         "stale_handle": "src/core/context.cpp"}
BUDGET = 4096


def check_citations(root: Path, evidence: list, target: str, task: str):
    """Validate every returned line and require the intended implementation."""
    rank = None
    for i, span in enumerate(evidence, 1):
        path = root / span["path"]
        if not path.resolve().is_relative_to(root.resolve()) or not path.is_file():
            raise ValueError("invalid citation path")
        lines = path.read_bytes().split(b"\n")
        line = span["start"]
        if (not 1 <= line <= len(lines) or line != span["end"] or
                lines[line - 1].removesuffix(b"\r") != span["text"].encode()):
            raise ValueError("invalid citation")
        if rank is None and span["path"] == target and task in span["text"]:
            rank = i
    if rank is None:
        raise ValueError(f"missing implementation for {task}")
    return rank


def stage(root):
    patterns = ["src/*/*.cpp", "src/*/*.hpp", "cmake/*.cmake", "cmake/*.sh", "tests/*.py",
                "tests/*.mjs", "tests/fixtures/*.cpp", "tests/fixtures/*.txt", "eval/*.py",
                "eval/*.json", "README.md", "CMakeLists.txt", "LICENSE"]
    tracked = subprocess.check_output(["git", "ls-files", "-z", "--", *patterns], cwd=REPO, timeout=10)
    paths = set(tracked.decode().rstrip("\0").split("\0")) | {"eval/exact_edit.py"}
    # Don't return the drivers' query strings as search hits.
    paths.difference_update({"eval/self_bench.py", "eval/token_bench.py"})
    size = 0
    for name in sorted(paths):
        source = REPO / name
        if (source.resolve() != source or not source.is_file() or source.stat().st_nlink != 1
                or source.stat().st_size > 4 * 1024 * 1024):
            raise ValueError("expected bounded, unlinked project sources")
        dest = root / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        size += dest.write_bytes(source.read_bytes())
    return {"files": len(paths), "bytes": size}


def summary(samples):
    result = {"n": len(samples), "median_ms": round(statistics.median(samples), 3)}
    if len(samples) >= 30:
        result["p95_ms"] = round(sorted(samples)[math.ceil(.95 * len(samples)) - 1], 3)
    return result


def rpc(server, method, params, request_id=None):
    message = dict(jsonrpc="2.0", method=method, params=params)
    if request_id is not None:
        message["id"] = request_id
    raw = json.dumps(message).encode() + b"\n"
    start = time.perf_counter_ns()
    server.stdin.write(raw)
    server.stdin.flush()
    if request_id is None:
        return
    if not select.select([server.stdout], [], [], 10)[0]:
        raise TimeoutError("MCP response timeout")
    wire = server.stdout.readline()
    elapsed = (time.perf_counter_ns() - start) / 1e6
    response = json.loads(wire)
    if (response.get("id") != request_id or response.get("jsonrpc") != "2.0" or
            "result" not in response or response["result"].get("isError")):
        raise ValueError(f"MCP {method} failed")
    return response["result"], elapsed, len(wire.rstrip(b"\n"))


@contextmanager
def mcp_session(exe, scope):
    with subprocess.Popen([exe, "mcp", *scope], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
        try:
            info, _, _ = rpc(server, "initialize", dict(protocolVersion="2025-06-18", capabilities={},
                                                       clientInfo=dict(name="self-bench", version="1")), "init")
            if info["protocolVersion"] != "2025-06-18":
                raise ValueError("unexpected MCP protocol version")
            rpc(server, "notifications/initialized", {})
            yield server
            server.stdin.close()
            if server.wait(timeout=10):
                raise ValueError("MCP shutdown failed")
        finally:
            if server.poll() is None:
                server.kill()


def benchmark(exe, root, state):
    corpus = stage(root)
    scope = ["--root", str(root), "--state-dir", str(state)]

    def cli(op, *args, expected=0):
        start = time.perf_counter_ns()
        proc = subprocess.run([exe, op, *scope, "--json", *args], capture_output=True, timeout=15)
        elapsed = (time.perf_counter_ns() - start) / 1e6
        if proc.returncode != expected:
            raise ValueError(f"CLI {op} exited {proc.returncode}, expected {expected}")
        return json.loads(proc.stdout), elapsed, len(proc.stdout.rstrip(b"\n"))

    initial, cold, _ = cli("index")
    if initial["mode"] != "lexical_only" or not initial["coverage"]["complete"]:
        raise ValueError("expected complete eligible lexical coverage")
    corpus.update({key: initial[key] for key in ("indexed", "excluded", "spans", "mode")})
    unchanged = []
    for _ in range(10):
        current, ms, _ = cli("index")
        if current != initial:
            raise ValueError("unstable unchanged index")
        unchanged.append(ms)

    times = {"cli": [], "mcp": []}
    queries = {}
    references = {}
    budget = ["--budget-bytes", str(BUDGET)]
    with mcp_session(exe, scope) as server:
        for i, task in enumerate(list(TASKS) * 11):
            pair = {}
            for channel in (("mcp", "cli") if i % 2 else ("cli", "mcp")):
                if channel == "cli":
                    packet, ms, size = cli("context", "--task", task, *budget)
                else:
                    args = dict(task=task, budget=dict(bytes=BUDGET))
                    result, ms, wire = rpc(server, "tools/call", dict(name="context", arguments=args), i)
                    payload = result["content"][0]["text"]
                    packet, size = json.loads(payload), len(payload.encode())
                if size > BUDGET or packet.get("errors") or packet["mode"] != initial["mode"]:
                    raise ValueError(f"invalid {channel} packet for {task}")
                pair[channel] = packet
                if i >= len(TASKS):
                    times[channel].append(ms)
            if pair["cli"] != pair["mcp"] or packet != references.setdefault(task, packet):
                raise ValueError(f"inconsistent responses for {task}")
            if (not packet["coverage"]["complete"] or
                    packet["coverage"].get("excluded", 0) != initial["excluded"]):
                raise ValueError("missing exclusion accounting")
            if task not in queries:
                rank = check_citations(root, packet["evidence"], TASKS[task], task)
                queries[task] = dict(rank=rank, returned=len(packet["evidence"]),
                                     omitted=packet["omitted"]["spans"], payload_bytes=size,
                                     mcp_wire_bytes=wire)

    task = "ambiguous_match"
    span = references[task]["evidence"][queries[task]["rank"] - 1]
    handle = ["--handle", span["handle"]]
    if cli("expand", *handle, *budget)[0]["evidence"][0]["text"] != span["text"]:
        raise ValueError("expansion mismatch")
    target = root / TASKS[task]
    original = target.read_bytes()
    marker = "branchlore" + "RefreshProbe"
    edited = replace_exact(target.read_bytes(), expected=original, old=span["text"],
                           new=span["text"] + "  # " + marker)
    target.write_bytes(edited)
    changed, refresh, _ = cli("index")
    if changed["changed_files"] != 1 or changed["generation"] == initial["generation"]:
        raise ValueError("one-file change not detected")
    stale = cli("expand", *handle, *budget, expected=1)[0]
    if stale["evidence"] or stale["errors"] != [{"handle": span["handle"], "error": "stale_handle"}]:
        raise ValueError("stale handle was not refused")
    fresh = cli("context", "--task", marker, *budget)[0]
    check_citations(root, fresh["evidence"], TASKS[task], marker)
    return dict(scripted=True, corpus=corpus, budget_bytes=BUDGET, warmup_pairs=len(TASKS),
                fresh_index_ms=round(cold, 3), unchanged_index=summary(unchanged),
                one_file_index_ms=round(refresh, 3), cli=summary(times["cli"]), mcp=summary(times["mcp"]),
                queries=queries, edit_rediscovered=True, stale_refused=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="branchlore-self-") as tmp:
        report = benchmark(args.exe, Path(tmp) / "source", Path(tmp) / "state")
    print(json.dumps(report, indent=2))
