"""Compare model-visible lookup text on the same local BranchLore sources."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from exact_edit import replace_exact
from self_bench import BUDGET, TASKS, mcp_session, rpc, stage, summary


UNDERSTAND = {"budget_too_small": "src/core/context.cpp", "randomblob": "src/core/refresh.cpp",
              "valid_calls": "eval/compare.py"}
TARGETS = {**TASKS, **UNDERSTAND}
PROFILES = ("normal", "compact", "grouped")
LOOKUPS = ("normal", "compact", "windows", "grouped", "grouped_windows", "focused", "scoped")
VARIANTS = ("rg", "rg_scoped", *LOOKUPS)


def decode_rows(rows):
    path = None
    hits = []
    seen = set()
    for row in rows:
        if len(row) == 3:
            path, start, text = row
        elif len(row) == 2 and path:
            start, text = row
        else:
            raise ValueError("missing grouped path")
        for line in range(start, start + text.count("\n") + 1):
            if (path, line) in seen:
                raise ValueError("duplicate grouped context")
            seen.add((path, line))
        hits.append([path, start, text])
    return hits


def required_read(path, source, center, radius, hits):
    found = set()
    for name, start, text in hits:
        if name != path:
            continue
        lines = text.split("\n")
        if start < 1 or source[start - 1:start - 1 + len(lines)] != lines:
            raise ValueError(f"incorrect source in {path}")
        found.update(range(start, start + len(lines)))
    if center not in found:
        raise ValueError(f"missing target in {path}")
    window = range(max(1, center - radius), min(len(source), center + radius) + 1)
    if found.issuperset(window):
        return ""
    return "".join(f"{path}:{n}:{source[n - 1]}\n" for n in window)


def warm_searches(server, calls, packets):
    pairs = []
    for task in TARGETS:
        pairs.append(((task, "grouped"), (task, "scoped")))
        if task in UNDERSTAND:
            pairs.append(((task, "focused"), (task, "scope_focus")))
    times = {"focused": [], "scoped": []}
    request_id = len(packets)
    for cycle in range(10):
        for i, pair in enumerate(pairs):
            for key in (pair if (i + cycle) % 2 else reversed(pair)):
                result, ms, _ = rpc(server, "tools/call", calls[key], request_id)
                request_id += 1
                if result["content"][0]["text"] != packets[key][0]:
                    raise ValueError(f"unstable warm search for {key}")
                times["scoped" if "scope" in calls[key]["arguments"] else "focused"].append(ms)
    return {name: summary(samples) for name, samples in times.items()}


def collect(exe, root, state, profile, centers):
    scope = ["--root", str(root), "--state-dir", str(state)]
    if profile != "normal":
        scope.append("--compact")
    if profile == "grouped":
        scope.append("--grouped")
    packets, calls = {}, {}
    with mcp_session(exe, scope) as server:
        tools = rpc(server, "tools/list", {}, "list")[0]["tools"]
        for task, path in TARGETS.items():
            variants = [profile]
            if profile == "grouped":
                variants.append("scoped")
            if task in UNDERSTAND and profile != "normal":
                variants.extend(["windows"] if profile == "compact" else ["grouped_windows", "focused", "scope_focus"])
            for variant in variants:
                args = {"task": task}
                if profile == "normal":
                    args["budget"] = {"bytes": BUDGET}
                if variant in ("scoped", "scope_focus"):
                    args["scope"] = path.split("/", 1)[0]
                if variant not in (profile, "scoped"):
                    args["around"] = 4
                if variant in ("focused", "scope_focus"):
                    args["focus"] = f"{path}:{centers[task]}"
                call = dict(name="context" if profile == "normal" else "search", arguments=args)
                result, _, _ = rpc(server, "tools/call", call, len(packets))
                payload = result["content"][0]["text"]
                packet = json.loads(payload)
                if len(payload.encode()) > BUDGET or packet["mode"] != "lexical_only":
                    raise ValueError(f"unexpected budget or mode for {task}")
                if profile == "normal":
                    hits = [[s["path"], s["start"], s["text"]] for s in packet["evidence"]]
                elif profile == "grouped":
                    hits = decode_rows(packet["rows"])
                else:
                    hits = packet["lines"]
                if "scope" in args and any(not hit[0].startswith(args["scope"] + "/") for hit in hits):
                    raise ValueError(f"out-of-scope citation for {task}")
                packets[task, variant] = payload, hits
                calls[task, variant] = call
        timings = warm_searches(server, calls, packets) if profile == "grouped" else {}
    return json.dumps(tools, separators=(",", ":")), packets, timings


def count_tokens(samples):
    # Each tool result is tokenized independently, including any follow-up read.
    script = """
        const {encode} = require('gpt-tokenizer/encoding/o200k_base');
        const samples = JSON.parse(require('node:fs').readFileSync(0, 'utf8'));
        for (const [key, parts] of Object.entries(samples))
            samples[key] = parts.reduce((n, text) => n + encode(text).length, 0);
        console.log(JSON.stringify(samples));
    """
    raw = subprocess.check_output(["node", "-e", script], input=json.dumps(samples).encode(), timeout=30)
    return json.loads(raw)


def reduced(schemas, totals):
    return schemas["compact"] < schemas["normal"] and totals["compact"] < totals["normal"]


def measure(exe, root, state):
    corpus = stage(root)
    centers = {}
    for task, path in TARGETS.items():
        lines = (root / path).read_text().splitlines()
        # randomblob and budget_too_small each occur more than once in the target file.
        marker = {"randomblob": "UPDATE spans SET handle",
                  "budget_too_small": 'throw Error("budget_too_small");'}.get(task, task)
        matches = [n for n, text in enumerate(lines, 1)
                   if (text.strip() == marker if task == "budget_too_small"
                       else marker in text and task in text)]
        if len(matches) != 1:
            raise ValueError(f"expected a unique implementation target for {task}, found {len(matches)}")
        centers[task] = matches[0]
    samples, packets, timings = {}, {}, {}
    for profile in PROFILES:
        schema, results, times = collect(exe, root, state, profile, centers)
        samples[profile] = [schema]
        packets.update(results)
        timings.update(times)
    for task, path in TARGETS.items():
        raw = (root / path).read_bytes()
        source = raw.decode().splitlines()
        center = centers[task]
        radius = 4 if task in UNDERSTAND else 0
        target = source[center - 1]
        for variant, directory in (("rg", "."), ("rg_scoped", "./" + path.split("/", 1)[0])):
            rg = subprocess.check_output(["rg", "--no-config", "-n", "--no-heading", "--color", "never",
                                          "--sort", "path", "-F", task, directory], cwd=root, timeout=15).decode()
            if f"./{path}:{center}:{target}" not in rg.splitlines():
                raise ValueError(f"{variant} missed {task}")
            samples[f"{task}:{variant}"] = [rg, required_read(path, source, center, radius, [[path, center, target]])]
        if not radius:
            packets[task, "windows"] = packets[task, "compact"]
            packets[task, "grouped_windows"] = packets[task, "focused"] = packets[task, "grouped"]
        for variant in LOOKUPS:
            payload, hits = packets[task, variant]
            if variant == "scoped" and radius:
                required_read(path, source, center, 0, hits)
                payload, hits = packets[task, "scope_focus"]
            followup = required_read(path, source, center, radius, hits)
            if variant in ("focused", "scoped") and radius:
                if followup or len(hits) != 1:
                    raise ValueError(f"incomplete or unrelated focus for {task}")
                # A focused read needs the initial lookup that identified the match.
                first = "scoped" if variant == "scoped" else "grouped"
                samples[f"{task}:{variant}"] = [packets[task, first][0], payload]
                continue
            if radius == 0:
                replacement = target.replace(task, task + "_probe")
                replace_exact(raw, expected=raw, old=target, new=replacement)
            samples[f"{task}:{variant}"] = [payload, followup]
    costs = count_tokens(samples)
    by_task = {task: {v: costs[f"{task}:{v}"] for v in VARIANTS} for task in TARGETS}
    totals = {v: sum(row[v] for row in by_task.values()) for v in VARIANTS}
    schemas = {profile: costs[profile] for profile in PROFILES}
    return dict(scripted=True, encoding="o200k_base", corpus=corpus, budget_bytes=BUDGET,
                schema_tokens=schemas, compact_reduces_both=reduced(schemas, totals),
                grouped_reduces_lookups=totals["grouped"] < totals["compact"],
                focus_reduces_windows=totals["focused"] < totals["windows"],
                lookup_tokens=by_task, total_lookup_tokens=totals, warm_mcp=timings)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="branchlore-tokens-") as tmp:
        result = measure(args.exe, Path(tmp) / "source", Path(tmp) / "state")
    print(json.dumps(result, indent=2))
    if not result["compact_reduces_both"]:
        raise SystemExit("compact mode did not reduce both lookup and schema tokens")
    if not result["grouped_reduces_lookups"] or not result["focus_reduces_windows"]:
        raise SystemExit("grouped lookup or focused window regression")
