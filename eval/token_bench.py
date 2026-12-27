"""Compare model-visible lookup text on the same local BranchLore sources.

If a target line is absent from a 4,096-byte answer, the command prints the
target's rank, the match count and the smallest budget that returns it, then
exits 3. That miss is distinct from a crash.
"""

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
MAX_BUDGET = 1048576
MISS_EXIT = 3


class MissingTarget(Exception):
    """A required implementation line was absent from a budgeted answer."""

    def __init__(self, task, path, line, variant):
        super().__init__(f"missing target in {path}")
        self.task = task
        self.path = path
        self.line = line
        self.variant = variant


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


def answer_hits(packet, profile):
    if profile == "normal":
        return [[span["path"], span["start"], span["text"]] for span in packet["evidence"]]
    if profile == "grouped":
        return decode_rows(packet["rows"])
    return packet["lines"]


def lookup_call(task, path, center, variant, budget):
    profile = "normal" if variant == "normal" else ("grouped" if variant in
              ("grouped", "grouped_windows", "focused", "scoped", "scope_focus") else "compact")
    args = {"task": task}
    if profile == "normal":
        args["budget"] = {"bytes": budget}
    if variant in ("scoped", "scope_focus"):
        args["scope"] = path.split("/", 1)[0]
    if variant in ("windows", "grouped_windows", "focused", "scope_focus"):
        args["around"] = 4
    if variant in ("focused", "scope_focus"):
        args["focus"] = f"{path}:{center}"
    return profile, dict(name="context" if profile == "normal" else "search", arguments=args)


def omitted_count(packet, profile):
    omitted = packet.get("omitted", 0)
    if profile == "normal":
        return omitted.get("spans", 0) if isinstance(omitted, dict) else omitted
    return omitted or 0


def lookup_packet(exe, root, state, server, task, path, center, variant, budget, request_id):
    profile, call = lookup_call(task, path, center, variant, budget)
    if profile == "normal":
        result, _, _ = rpc(server, "tools/call", call, request_id)
        packet = json.loads(result["content"][0]["text"])
    else:
        command = [exe, "context", "--root", str(root), "--state-dir", str(state), "--json",
                   "--compact", "--task", task, "--budget-bytes", str(budget)]
        if profile == "grouped":
            command.append("--grouped")
        if variant in ("windows", "grouped_windows", "focused", "scope_focus"):
            command.extend(["--around", "4"])
        if variant in ("scoped", "scope_focus"):
            command.extend(["--scope", path.split("/", 1)[0]])
        if variant in ("focused", "scope_focus"):
            command.extend(["--focus", f"{path}:{center}"])
        proc = subprocess.run(command, capture_output=True, timeout=15)
        if proc.returncode:
            raise ValueError(f"CLI context exited {proc.returncode} while describing a missing target")
        packet = json.loads(proc.stdout)
    return packet, answer_hits(packet, profile), profile


def target_rank(hits, path, line):
    for rank, hit in enumerate(hits, 1):
        start, text = hit[1], hit[2]
        if hit[0] == path and start <= line < start + text.count("\n") + 1:
            return rank
    return None


def describe_miss(exe, root, state, miss):
    scope = ["--root", str(root), "--state-dir", str(state)]
    server = None
    session = None
    if miss.variant == "normal":
        session = mcp_session(exe, scope)
        server = session.__enter__()
    try:
        packet, hits, profile = lookup_packet(exe, root, state, server, miss.task, miss.path,
                                              miss.line, miss.variant, MAX_BUDGET, 1)
        rank = target_rank(hits, miss.path, miss.line)
        matches = len(hits)
        smallest = None
        # Packing can drop a later span as the budget grows, so scan upward.
        for budget in range(BUDGET + 1, MAX_BUDGET + 1):
            packet, found, profile = lookup_packet(exe, root, state, server, miss.task, miss.path,
                                                   miss.line, miss.variant, budget, budget)
            if target_rank(found, miss.path, miss.line):
                smallest = budget
                break
            if omitted_count(packet, profile) == 0:
                break
    finally:
        if session is not None:
            session.__exit__(None, None, None)
    return dict(missing_target=True, task=miss.task, path=miss.path, line=miss.line,
                variant=miss.variant, rank=rank, matches=matches, budget_bytes=BUDGET,
                smallest_budget_bytes=smallest, exit_code=MISS_EXIT)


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
                try:
                    required_read(path, source, center, 0, hits)
                except ValueError as error:
                    if str(error).startswith("missing target"):
                        raise MissingTarget(task, path, center, "scoped") from error
                    raise
                payload, hits = packets[task, "scope_focus"]
            try:
                followup = required_read(path, source, center, radius, hits)
            except ValueError as error:
                if str(error).startswith("missing target"):
                    raise MissingTarget(task, path, center, variant) from error
                raise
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
        root, state = Path(tmp) / "source", Path(tmp) / "state"
        try:
            result = measure(args.exe, root, state)
        except MissingTarget as miss:
            print(json.dumps(describe_miss(args.exe, root, state, miss), indent=2))
            raise SystemExit(MISS_EXIT)
    print(json.dumps(result, indent=2))
    if not result["compact_reduces_both"]:
        raise SystemExit("compact mode did not reduce both lookup and schema tokens")
    if not result["grouped_reduces_lookups"] or not result["focus_reduces_windows"]:
        raise SystemExit("grouped lookup or focused window regression")
