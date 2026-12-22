"""Replay inert retrieval fixtures, or score matched independent evaluator records."""

import argparse
from collections import Counter, defaultdict
import hashlib
import json
import math
from pathlib import Path
import random
import re
import subprocess
import tempfile
import time

FROZEN = "98e09ab02128de4085c3087f7618937ec62c91c9b50244c36cd2cf9fd59eb294"


def search(root, task, budget):
    matches = []
    terms = set(re.findall(r"\w+", task.casefold()))
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        for number, line in enumerate(path.read_text().splitlines(), 1):
            if terms.intersection(re.findall(r"\w+", line.casefold())):
                span = {"path": path.relative_to(root).as_posix(), "start": number, "text": line}
                if len(json.dumps({"evidence": matches + [span]}).encode()) <= budget:
                    matches.append(span)
    return json.dumps({"evidence": matches}).encode()


def replay(exe, model=None):
    data = Path(__file__).with_name("blind.json").read_bytes()
    if hashlib.sha256(data).hexdigest() != FROZEN:
        raise ValueError("manifest changed; freeze a separate evaluation before comparing")
    manifest = json.loads(data)
    variants = {"literal": None, "bm25": ["--retrieval", "bm25"], "lexical": ["--graph", "off"],
                "graph": ["--retrieval", "graph"], "graph_spans": ["--retrieval", "graph_spans"],
                "lexical_graph": ["--graph", "on"]}
    if model:
        variants.update(dense=["--retrieval", "dense"], hybrid=["--graph", "off"], hybrid_graph=["--graph", "on"])
    results = {}
    for name, flags in variants.items():
        hits = expected = empty_correct = empty_cases = size = elapsed = initial = 0
        for case in manifest["families"]:
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp) / "source"
                root.mkdir()
                for path, text in case["files"].items():
                    (root / path).write_text(text)
                scope = ["--root", str(root), "--state-dir", str(Path(tmp) / "state")]
                embedding = name in ("dense", "hybrid", "hybrid_graph")
                if embedding:
                    scope.extend(["--model", model])
                if flags is not None:
                    start = time.monotonic_ns()
                    subprocess.check_output([exe, "index", *scope], timeout=180)
                    initial += time.monotonic_ns() - start
                for path, text in case.get("update", {}).items():
                    (root / path).write_text(text)
                start = time.monotonic_ns()
                if flags is None:
                    raw = search(root, case["task"], manifest["budget"])
                else:
                    raw = subprocess.check_output([exe, "context", *scope, *flags, "--memory", "off",
                                                   "--task", case["task"], "--budget-bytes",
                                                   str(manifest["budget"])], timeout=180).rstrip(b"\n")
                elapsed += time.monotonic_ns() - start
                size += len(raw)
                packet = json.loads(raw)
                if embedding and packet["mode"] != "hybrid":
                    raise ValueError("model unavailable; refusing to score lexical results as hybrid")
                if len(raw) > manifest["budget"]:
                    raise ValueError("over budget")
                found = set()
                if name == "graph":
                    for link in packet["structure"]["relationships"]:
                        found.add(f"{link['path']}:{link['line']}")
                        if "target" in link:
                            found.add(f"{link['target']}:{link['target_line']}")
                for span in packet["evidence"]:
                    source = root / span["path"]
                    if not source.resolve().is_relative_to(root.resolve()) or span["start"] < 1 or \
                            source.read_text().splitlines()[span["start"] - 1] != span["text"]:
                        raise ValueError("invalid citation")
                    found.add(f"{span['path']}:{span['start']}")
                hits += len(found.intersection(case["expected"]))
                expected += len(case["expected"])
                if not case["expected"]:
                    empty_cases += 1
                    empty_correct += not found
        results[name] = dict(hits=hits, expected=expected, empty_correct=empty_correct,
                             empty_cases=empty_cases, response_bytes=size,
                             index_ms=round(initial / 1e6, 2), query_ms=round(elapsed / 1e6, 2))
    return {"fixture_only": True, "manifest": FROZEN, "variants": results, "verified_fixes": None}


def metrics(rows):
    fixes = sum(r["verified"] for r in rows)

    def total(field):
        return sum(r[field] for r in rows)

    tokens = total("input_tokens") + total("output_tokens") + total("generation_tokens")
    calls = total("calls")
    return dict(attempts=len(rows), fixes=fixes, resolution=fixes / len(rows),
                regressions=total("regressions"), harmful=total("harmful"), missed=total("missed"),
                tokens=tokens, calls=calls,
                tokens_per_fix=tokens / fixes if fixes else None,
                calls_per_fix=calls / fixes if fixes else None,
                elapsed_ms=total("elapsed_ms"), review_ms=total("review_ms"))


QUALITY_COUNTS = ("regressions", "harmful", "missed")


def repair_comparison(baseline, candidate):
    def reduction(cost):
        # Cross-multiply the per-fix ratios before dividing, including failed attempts.
        denominator = baseline[cost] * candidate["fixes"]
        if not denominator or not baseline["fixes"]:
            return None
        return 100 * (denominator - candidate[cost] * baseline["fixes"]) / denominator

    return {
        "token_reduction_pct": reduction("tokens"),
        "call_reduction_pct": reduction("calls"),
        "resolution_change": candidate["resolution"] - baseline["resolution"],
        **{f"{field}_per_attempt_change": (candidate[field] - baseline[field]) / baseline["attempts"]
           for field in QUALITY_COUNTS},
    }


def repair_gate(observed, intervals, family_count, min_families):
    limits = {f"{field}_per_attempt_change": 0 for field in QUALITY_COUNTS}
    targets = {"token_reduction_pct": 25, "call_reduction_pct": 20, "resolution_change": 0, **limits}
    checks = {}
    reasons = []
    failed = False
    if min_families is None:
        reasons.append("no_minimum_family_count")
    elif family_count < min_families:
        reasons.append("insufficient_families")
    for key, target in targets.items():
        value, bounds = observed[key], intervals[key]
        lower_is_better = key in limits
        met = None if value is None else (value <= target if lower_is_better else value >= target)
        checks[key] = dict(observed=value, target=target, met=met, interval_95pct=bounds)
        if met is False:
            failed = True
            reasons.append(f"{key}:missed")
        elif met is None:
            reasons.append(f"{key}:undefined")
        elif bounds is None or (bounds[1] > target if lower_is_better else bounds[0] < target):
            reasons.append(f"{key}:uncertain")
    status = "not_met" if failed else "inconclusive" if reasons else "supported"
    return dict(status=status, reasons=reasons, checks=checks)


def score(rows, min_families=None):
    if min_families is not None and (type(min_families) is not int or min_families < 2):
        raise ValueError("minimum family count must be at least two")
    groups = defaultdict(dict)
    for number, r in enumerate(rows, start=1):
        if not isinstance(r, dict) or not all(isinstance(r.get(k), str) and r[k].strip()
                                             for k in ("family", "task", "session", "solver", "variant")):
            raise ValueError(f"row {number}: missing match identity")
        if type(r.get("seed")) is not int and not (isinstance(r.get("seed"), str) and r["seed"].strip()):
            raise ValueError(f"row {number}: invalid seed")
        for k in ("input_tokens", "output_tokens", "generation_tokens", "calls", "regressions",
                  "harmful", "missed", "elapsed_ms", "review_ms", "budget"):
            if type(r.get(k)) is not int or r[k] < 0 or (k == "budget" and r[k] == 0):
                raise ValueError(f"row {number}: invalid {k}")
        key = (r["family"], r["task"], r["seed"], r["session"], r["solver"], r["budget"])
        if r["variant"] in groups[key] or type(r.get("verified")) is not bool:
            raise ValueError(f"row {number}: duplicate or invalid observation")
        groups[key][r["variant"]] = r
    variants = sorted({r["variant"] for r in rows})
    if "baseline" not in variants or len(variants) < 2 or any(sorted(g) != variants for g in groups.values()):
        raise ValueError("unmatched comparisons")
    aggregates = {v: metrics([g[v] for g in groups.values()]) for v in variants}
    families = defaultdict(list)
    for key, group in groups.items():
        families[key[0]].append(group)
    clusters = [families[name] for name in sorted(families)]
    intervals, gates = {}, {}
    differences = ("resolution", "tokens_per_fix", "calls_per_fix")
    for v in variants:
        if v == "baseline":
            continue
        observed = repair_comparison(aggregates["baseline"], aggregates[v])
        # Resample the same paired families for every variant, independent of input order.
        rng = random.Random(42)
        draws = defaultdict(list)
        if len(families) > 1:
            for _ in range(1000):
                sample = [g for cluster in rng.choices(clusters, k=len(clusters)) for g in cluster]
                a, b = (metrics([g[variant] for g in sample]) for variant in ("baseline", v))
                for key in differences:
                    if a[key] is not None and b[key] is not None:
                        draws[key].append(b[key] - a[key])
                for key, value in repair_comparison(a, b).items():
                    if value is not None:
                        draws[key].append(value)
        bounds = {}
        for key in (*differences, *observed):
            values = sorted(draws[key])
            bounds[key] = [values[24], values[974]] if len(values) == 1000 else None
        intervals[v] = {k: bounds[k] for k in differences}
        gates[v] = repair_gate(observed, bounds, len(families), min_families)
    return {"families": len(families), "variants": aggregates, "paired_difference_95pct": intervals,
            "min_families": min_families, "repair_gates": gates}


def agent_usage(rows, edited):
    fields = {"input_tokens", "cached_input_tokens", "output_tokens", "generation_tokens", "total_tokens"}
    totals = Counter(requests=0, failed_requests=0)
    complete = True
    for number, row in enumerate(rows, 1):
        if "requests" not in row:
            complete = False
            continue
        requests = row["requests"]
        if not isinstance(requests, list) or not requests:
            raise ValueError(f"row {number}: expected nonempty request list")
        inputs = 0
        for index, req in enumerate(requests, 1):
            if req is None:
                complete = False
                continue
            if (not isinstance(req, dict) or set(req) != fields | {"failed"} or
                    type(req["failed"]) is not bool or
                    any(type(req[k]) is not int or req[k] < 0 for k in fields) or
                    req["cached_input_tokens"] > req["input_tokens"] or
                    req["total_tokens"] != req["input_tokens"] + req["output_tokens"] + req["generation_tokens"]):
                raise ValueError(f"row {number}: invalid usage for request {index}")
            inputs += req["input_tokens"]
            totals["requests"] += 1
            totals["failed_requests"] += req["failed"]
            for field in fields:
                totals[field] += req[field]
        if None not in requests and row["schema_tokens"] is not None and row["schema_tokens"] > inputs:
            raise ValueError(f"row {number}: schema cost exceeds full input")
    if not complete:
        return None
    return dict(totals, fresh_input_tokens=totals["input_tokens"] - totals["cached_input_tokens"],
                tokens_per_attempt=totals["total_tokens"] / len(rows),
                tokens_per_edited_attempt=totals["total_tokens"] / edited if edited else None)


def tool_fit(rows):
    if not rows:
        raise ValueError("no tool observations")
    retrieval = Counter()
    edits = Counter()
    fields = {"exposed", "retrieval", "edits", "exhausted", "schema_tokens"}
    outcomes = {"malformed", "invalid", "tool_error", "truncated", "packet", "relevant", "unknown"}
    edit_results = {"accepted", "stale_snapshot", "empty_match", "match_not_found",
                    "ambiguous_match", "unchanged_replacement", "rejected", "unknown"}
    for number, row in enumerate(rows, 1):
        if not isinstance(row, dict) or set(row) - {"requests"} != fields:
            raise ValueError(f"row {number}: expected only tool observation fields")
        tokens = row["schema_tokens"]
        if (type(row["exposed"]) is not bool or type(row["exhausted"]) is not bool or
                (tokens is not None and (type(tokens) is not int or tokens < 0))):
            raise ValueError(f"row {number}: invalid exposure, exhaustion or schema cost")
        for field, allowed in (("retrieval", outcomes), ("edits", edit_results)):
            if not isinstance(row[field], list) or any(not isinstance(x, str) or x not in allowed
                                                       for x in row[field]):
                raise ValueError(f"row {number}: invalid {field} outcomes")
        if not row["exposed"] and (row["retrieval"] or tokens):
            raise ValueError(f"row {number}: retrieval or schema cost without exposure")
        retrieval.update(row["retrieval"])
        edits.update(row["edits"])

    costs = [row["schema_tokens"] for row in rows]
    packets = retrieval["packet"] + retrieval["relevant"]
    edited = sum("accepted" in r["edits"] for r in rows)
    return dict(attempts=len(rows), exposed=sum(r["exposed"] for r in rows),
                exposed_without_call=sum(r["exposed"] and not r["retrieval"] for r in rows),
                attempted_retrieval=sum(bool(r["retrieval"]) for r in rows),
                valid_calls=packets + retrieval["tool_error"] + retrieval["truncated"],
                successful_packets=packets, relevant_attempts=sum("relevant" in r["retrieval"] for r in rows),
                edit_attempts=sum(edits.values()),
                attempts_with_accepted_edit=edited, agent_usage=agent_usage(rows, edited),
                relevant_and_edited_attempts=sum("relevant" in r["retrieval"] and "accepted" in r["edits"]
                                                 for r in rows),
                exhausted=sum(r["exhausted"] for r in rows), retrieval=retrieval, edits=edits,
                schema_tokens=None if None in costs else sum(costs))


def prefix(rows):
    orders = {"relevance", "canonical", "stable_first"}
    groups = defaultdict(dict)
    for row in rows:
        key = tuple(row[f] for f in ("project", "task", "seed", "model", "tokenizer", "format",
                                     "span_set_digest", "temperature"))
        if row["order"] not in orders or row["order"] in groups[key] or row["temperature"] not in ("cold", "warm"):
            raise ValueError("invalid prefix comparison")
        for field in ("reused_tokens", "prefill_ms", "ttft_ms", "total_tokens"):
            x = row[field]
            if type(x) not in (int, float) or not math.isfinite(x) or x < 0:
                raise ValueError("invalid host telemetry")
        if type(row["verified"]) is not bool or row["reused_tokens"] > row["total_tokens"]:
            raise ValueError("invalid observation")
        groups[key][row["order"]] = row
    if not groups or any(set(g) != orders or (*k[:-1], "warm" if k[-1] == "cold" else "cold") not in groups
                         for k, g in groups.items()):
        raise ValueError("missing matched host telemetry")
    return {temp: {order: {field: sum(g[order][field] for k, g in groups.items() if k[-1] == temp)
                           for field in ("reused_tokens", "prefill_ms", "ttft_ms", "total_tokens", "verified")}
                   for order in sorted(orders)} for temp in ("cold", "warm")}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--exe")
    mode.add_argument("--attempts", type=Path)
    mode.add_argument("--prefix", type=Path)
    mode.add_argument("--tool-fit", type=Path)
    parser.add_argument("--model")
    parser.add_argument("--min-families", type=int,
                        help="predeclared minimum independent task families for --attempts (at least 2)")
    args = parser.parse_args()
    if args.min_families is not None and not args.attempts:
        parser.error("--min-families requires --attempts")
    if args.exe:
        result = replay(args.exe, args.model)
    else:
        try:
            source = args.attempts or args.prefix or args.tool_fit
            records = [json.loads(line) for line in source.read_text().splitlines()]
            if args.tool_fit:
                result = tool_fit(records)
            else:
                result = score(records, args.min_families) if args.attempts else prefix(records)
        except (OSError, ValueError, KeyError) as exc:
            parser.error(str(exc))
    print(json.dumps(result, indent=2))
