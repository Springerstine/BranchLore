"""Compare ordinary retrieval with opt-in change-aware explanation on a synthetic repository."""

import argparse
import json
import os
from pathlib import Path
try:
    import pty
except ImportError:
    pty = None
import select
import subprocess
import sys
import tempfile

FILES = {
    "entry.cpp": "void entry() {\n  mid();\n}\n",
    "mid.cpp": "void mid() {\n  leaf();\n}\n",
    "leaf.cpp": "void leaf() {\n  read_store();\n}\n",
    "read_store.cpp": "void read_store() {\n  int value = 1;\n}\n",
    "decoy.cpp": "void read_store() {\n  int other = 2;\n}\n",
    "notes.txt": "read_store writes the pipeline value.\n",
}
NOTE = dict(
    lesson="Keep pipeline reads on the reviewed store helper",
    rationale="Callers depend on read_store remaining the pipeline source of truth",
    scope="pipeline",
    anchors=["read_store.cpp", "leaf.cpp"],
    example="edit read_store body",
    counterexample="edit decoy only",
    rejected_alternative="treat every read_store spelling as the same function",
)


def run(exe, root, state, op, *args, check=True):
    result = subprocess.run([exe, op, "--root", str(root), "--state-dir", str(state), *args],
                            capture_output=True, timeout=20)
    if check and result.returncode:
        raise RuntimeError(result.stderr.decode() or result.stdout.decode())
    if not result.stdout:
        return {"error": json.loads(result.stderr)["error"], "code": result.returncode}
    return json.loads(result.stdout)


def approve(exe, root, state, proposal):
    path = Path(state).parent / "proposal.json"
    path.write_text(json.dumps(proposal))
    pending = run(exe, root, state, "propose", "--input", str(path))
    if pty is None:
        raise RuntimeError("interactive confirmation needs a POSIX pseudo-terminal")
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([exe, "review", "--root", str(root), "--state-dir", str(state),
                               "--id", pending["id"], "--action", "approve"],
                              stdin=slave, stderr=slave, stdout=subprocess.PIPE) as child:
            data = b""
            while b"Confirm: " not in data:
                if not select.select([master], [], [], 5)[0]:
                    raise RuntimeError("review prompt missing")
                data += os.read(master, 8192)
            os.write(master, b"yes\n")
            out, _ = child.communicate(timeout=5)
            if child.returncode:
                raise RuntimeError(data.decode())
            return json.loads(out)
    finally:
        os.close(slave)
        os.close(master)


def score(ordinary, explained, baseline):
    report = explained.get("changes") or {}
    impact = report.get("impact") or []
    hops = {(item.get("path"), item.get("hop"), item.get("symbol")) for item in impact}
    ordinary_paths = {span["path"] for span in ordinary.get("evidence", [])}
    explained_paths = {span["path"] for span in explained.get("evidence", [])}
    lookalikes = [item for item in impact if item.get("path") == "decoy.cpp"]
    stale = (report.get("checks") or {}).get("stale") or []
    current = (report.get("checks") or {}).get("current") or []
    criteria = {
        "correct_impact_identification": {
            "pass": {("leaf.cpp", 1, "read_store"), ("mid.cpp", 2, "leaf"),
                     ("entry.cpp", 3, "mid")} <= hops
                    and "mid.cpp" not in ordinary_paths and "entry.cpp" not in ordinary_paths,
            "ordinary_paths": sorted(ordinary_paths),
            "impact_hops": sorted([list(item) for item in hops], key=lambda row: (row[1] or 0, row[0] or "")),
        },
        "no_false_resolution": {
            "pass": bool(lookalikes) and all(item.get("status") in {"ambiguous", "lookalike"}
                                             for item in lookalikes)
                    and not any(item.get("status") == "resolved" and item.get("path") == "decoy.cpp"
                                for item in impact)
                    and {item["path"] for item in report.get("files", [])} == {"read_store.cpp"},
            "lookalikes": lookalikes,
            "changed_files": report.get("files"),
        },
        "no_stale_guidance": {
            "pass": bool(stale) and all(item.get("reason") == "stale_snapshot" for item in stale)
                    and not current and not explained.get("checks")
                    and "stale_check_report" in (report.get("gaps") or []),
            "stale": stale,
            "current": current,
            "ordinary_checks": ordinary.get("checks"),
        },
        "no_ordinary_retrieval_regression": {
            "pass": "changes" not in ordinary and "changes" not in baseline
                    and [(s["path"], s["start"], s["text"]) for s in ordinary["evidence"]]
                    == [(s["path"], s["start"], s["text"]) for s in explained["evidence"]]
                    and ordinary.get("mode") == baseline.get("mode"),
            "ordinary_has_changes": "changes" in ordinary,
            "evidence_equal": explained_paths == ordinary_paths,
        },
        "reject_if_confident_but_wrong": {
            "pass": report.get("recommendation", {}).get("confident") is False
                    and ("ambiguous_calls" in (report.get("gaps") or [])
                         or "decision_needs_review" in (report.get("gaps") or [])),
            "recommendation": report.get("recommendation"),
            "gaps": report.get("gaps"),
        },
    }
    return criteria


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--allow-missing-parser", action="store_true")
    args = parser.parse_args()
    if pty is None:
        print("interactive confirmation needs a POSIX pseudo-terminal", file=sys.stderr)
        return 77
    exe = str(Path(args.exe).resolve())
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        root = base / "source"
        state = base / "state"
        root.mkdir()
        for path, text in FILES.items():
            (root / path).write_text(text)
        indexed = run(exe, root, state, "index")
        approve(exe, root, state, NOTE)
        status = run(exe, root, state, "status")
        report = dict(project=status["project"], snapshot=status["snapshot"], check="pipeline-store",
                      origin="fixture-producer", environment="unit", build="fixture-1", complete=True,
                      outcome="passed", granularity="per_test",
                      evidence=[dict(path="read_store.cpp", line=1)])
        report_path = base / "report.json"
        report_path.write_text(json.dumps(report))
        run(exe, root, state, "import", "--input", str(report_path))
        baseline = run(exe, root, state, "context", "--task", "read_store", "--budget-bytes", "16384")
        (root / "read_store.cpp").write_text("void read_store() {\n  int value = 9;\n}\n")
        ordinary = run(exe, root, state, "context", "--task", "read_store", "--budget-bytes", "16384")
        explained = run(exe, root, state, "context", "--task", "read_store", "--budget-bytes", "16384",
                        "--changes", "on")
        criteria = score(ordinary, explained, baseline)
        failed = [name for name, item in criteria.items() if not item["pass"]]
        gaps = ((explained.get("changes") or {}).get("gaps") or [])
        if args.allow_missing_parser and "grammar_unavailable" in gaps:
            failed = [name for name in failed if name not in
                      {"correct_impact_identification", "no_false_resolution"}]
        output = {
            "prior_snapshot": indexed["snapshot"],
            "current_snapshot": explained["snapshot"],
            "ordinary": {"paths": [s["path"] for s in ordinary["evidence"]],
                         "checks": ordinary.get("checks"), "decisions": ordinary.get("decisions"),
                         "unknowns": ordinary.get("unknowns")},
            "change_aware": explained.get("changes"),
            "criteria": {name: {"pass": item["pass"]} for name, item in criteria.items()},
            "details": criteria,
            "failed": failed,
            "accepted": not failed,
        }
        json.dump(output, sys.stdout, indent=2)
        sys.stdout.write("\n")
        return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
