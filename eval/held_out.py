#!/usr/bin/env python3
"""Score repomem builds on the frozen queries in held_out.json.

usage: held_out.py --repos DIR NAME=REPOMEM...
DIR holds one checkout per repository, at the commit the query file names.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
GROUPED = ["--compact", "--grouped"]
STRUCTURED = {"callers": ["--retrieval", "graph"], "architecture": ["--architecture", "on"]}


def cited(text):
    packet, current = json.loads(text), None
    for row in packet.get("rows", []):
        if len(row) == 3:
            current, row = row[0], row[1:]
        yield current, row[0]
    for item in packet.get("evidence", []):
        yield item["path"], item["start"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repos", type=Path, required=True)
    parser.add_argument("builds", nargs="+")
    options = parser.parse_args()
    raw = (HERE / "held_out.json").read_bytes()
    suite = json.loads(raw)
    print("queries sha256", hashlib.sha256(raw).hexdigest())
    for name, repo in suite["repos"].items():
        head = subprocess.run(["git", "-C", options.repos / name, "rev-parse", "HEAD"],
                              capture_output=True, text=True, check=True).stdout.strip()
        if head != repo["commit"]:
            raise SystemExit(f"{name} is at {head}, not {repo['commit']}")
    for build in options.builds:
        name, exe = build.split("=", 1)
        results = {}
        largest = 0
        with tempfile.TemporaryDirectory() as state:
            for query in suite["queries"]:
                modes = {"grouped": GROUPED}
                if query["kind"] in STRUCTURED:
                    modes["structured"] = STRUCTURED[query["kind"]]
                for mode, flags in modes.items():
                    text = subprocess.run(
                        [exe, "context", "--root", options.repos / query["repo"], "--state-dir", state,
                         "--budget-bytes", "4096", *flags, "--task", query["query"]],
                        capture_output=True, text=True, check=True).stdout
                    largest = max(largest, len(text.encode()))
                    files = all(path in text for path in query["expected_files"])
                    lines = None
                    if query["expected_lines"]:
                        first, last = query["expected_lines"]
                        lines = any(path == query["expected_files"][0] and first <= line <= last
                                    for path, line in cited(text))
                    results.setdefault(mode, []).append((query["id"], files, lines))
        for mode, rows in results.items():
            labelled = [row for row in rows if row[2] is not None]
            print(f"{name} {mode}: files {sum(r[1] for r in rows)}/{len(rows)}, "
                  f"lines {sum(r[2] for r in labelled)}/{len(labelled)}, "
                  f"missed files {[r[0] for r in rows if not r[1]]}, "
                  f"missed lines {[r[0] for r in labelled if not r[2]]}")
        print(f"{name} largest packet {largest} bytes")


if __name__ == "__main__":
    main()
