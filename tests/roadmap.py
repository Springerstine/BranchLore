import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import unittest

EXE = Path(sys.argv.pop(1)).resolve()


def write_tree(root):
    files = {
        "pipeline/entry.cpp": "void entry() {\n  mid();\n}\n",
        "pipeline/mid.cpp": "void mid() {\n  leaf();\n}\n",
        "pipeline/leaf.cpp": "void leaf() {\n  read_store();\n}\n",
        "pipeline/read_store.cpp": "void read_store() {\n  int value = 1;\n}\n",
        "decoy/read_store.cpp": "void read_store() {\n  int other = 2;\n}\n",
        "docs/pipeline.md": "pipeline/read_store.cpp stores the reviewed pipeline value.\n",
        "notes.txt": "read_store writes the pipeline value.\n",
    }
    for path, text in files.items():
        dest = root / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(text, encoding="utf-8")


class Roadmap(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = self.base / "source"
        self.root.mkdir()
        self.state = self.base / "state"
        write_tree(self.root)
        self.note = dict(
            lesson="Keep pipeline reads on the reviewed store helper",
            rationale="Callers depend on read_store remaining the pipeline source of truth",
            scope="pipeline",
            anchors=["pipeline/read_store.cpp", "pipeline/leaf.cpp"],
            example="edit read_store body",
            counterexample="edit decoy only",
            rejected_alternative="treat every read_store spelling as the same function",
        )

    def cmd(self, operation, *args):
        return [str(EXE), operation, "--root", str(self.root), "--state-dir", str(self.state), *args]

    def call(self, operation, *args, error=None):
        result = subprocess.run(self.cmd(operation, *args), capture_output=True, timeout=20)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(json.loads(result.stderr)["error"], error)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        if result.stdout:
            return json.loads(result.stdout)
        return None

    def context(self, *args, task="read_store"):
        return self.call("context", "--task", task, "--budget-bytes", "16384", *args)

    def human(self, op, *args):
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(self.cmd(op, *args), stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE) as child:
                data = b""
                try:
                    while b"Confirm: " not in data:
                        self.assertTrue(select.select([master], [], [], 5)[0], data)
                        data += os.read(master, 8192)
                    os.write(master, b"yes\n")
                    out, _ = child.communicate(timeout=5)
                    self.assertEqual(child.returncode, 0, data)
                    return json.loads(out)
                finally:
                    if child.poll() is None:
                        child.kill()
        finally:
            os.close(slave)
            os.close(master)

    def submit(self, op, content):
        path = self.base / "input.json"
        path.write_text(json.dumps(content))
        return self.call(op, "--input", str(path))

    def test_defaults_omit_new_packets(self):
        packet = self.context()
        self.assertNotIn("architecture", packet)
        self.assertNotIn("explore", packet)
        mapped = self.context("--view", "repo_map", task="overview")
        self.assertGreaterEqual(len({span["path"] for span in mapped["evidence"]}), 6)
        self.call("context", "--compact", "--task", "read_store", "--task-map", "on",
                  error="invalid_arguments")
        self.call("context", "--task", "read_store", "--budget-bytes", "16384",
                  "--architecture", "maybe", error="invalid_arguments")

    def test_task_map_and_multihop_impact(self):
        default_map = self.context("--view", "repo_map", task="read_store")
        tasked = self.context("--view", "repo_map", "--task-map", "on", task="read_store")
        self.assertLess(len({s["path"] for s in tasked["evidence"]}),
                        len({s["path"] for s in default_map["evidence"]}))
        self.assertIn("pipeline/read_store.cpp", {s["path"] for s in tasked["evidence"]})
        one_hop = self.context("--view", "impact_slice", "--anchor", "pipeline/read_store.cpp",
                               task="read_store")
        multi = self.context("--view", "impact_slice", "--anchor", "pipeline/read_store.cpp",
                             "--impact-hops", "3", task="read_store")
        self.assertEqual(one_hop["structure"]["max_hops"], 1)
        self.assertEqual(multi["structure"]["max_hops"], 3)
        if "grammar_unavailable" not in multi["structure"]["gaps"]:
            one_paths = {s["path"] for s in one_hop["evidence"]}
            multi_paths = {s["path"] for s in multi["evidence"]}
            self.assertNotIn("pipeline/entry.cpp", one_paths)
            self.assertIn("pipeline/entry.cpp", multi_paths)
            self.assertTrue(any(item.get("hop") == 3 for item in multi["structure"].get("impact", [])))

    def test_architecture_docs_constraints_and_drift(self):
        self.call("index")
        packet = self.context("--architecture", "on", task="read_store")
        arch = packet["architecture"]
        names = {item["name"] for item in arch["subsystems"]}
        self.assertTrue({"pipeline", "decoy", "docs"} <= names)
        self.assertTrue(any(item.get("path") == "docs/pipeline.md" and
                            item.get("target") == "pipeline/read_store.cpp"
                            for item in arch["documentation"]))
        kinds = {item.get("kind") for item in arch["constraints"]}
        self.assertTrue({"documented_reference", "subsystem_membership"} <= kinds or
                        "cross_subsystem" in kinds)
        self.assertTrue(any(item.get("kind") == "documented_reference" for item in arch["constraints"]))
        self.assertFalse(arch["drift"])
        (self.root / "pipeline/read_store.cpp").write_text("void read_store() {\n  int value = 9;\n}\n")
        drifted = self.context("--architecture", "on", task="read_store")["architecture"]
        self.assertTrue(any(item.get("path") == "pipeline/read_store.cpp" for item in drifted["drift"]))
        self.assertTrue(any(item.get("kind") == "file_changed" for item in drifted["drift"]))
        (self.root / "pipeline/bridge.cpp").write_text("void bridge() {\n  read_store();\n}\n")
        (self.root / "cluster").mkdir()
        (self.root / "other").mkdir()
        (self.root / "cluster/a.cpp").write_text("void cluster_a() {\n  cluster_b();\n}\n")
        (self.root / "other/b.cpp").write_text("void cluster_b() {}\n")
        clustered = self.context("--architecture", "on", task="cluster_a")["architecture"]
        self.assertTrue(any({"cluster/a.cpp", "other/b.cpp"} <= set(item.get("files", []))
                            for item in clustered["subsystems"]))
        (self.root / "pipeline/read_store.cpp").unlink()
        broken = self.context("--architecture", "on", task="read_store")["architecture"]
        self.assertTrue(any(item.get("kind") == "missing_documented_target" and
                            item.get("target") == "pipeline/read_store.cpp"
                            for item in broken.get("violations", [])))

    def test_explore_report_and_review_dashboard(self):
        pending = self.submit("propose", self.note)
        explored = self.call("explore", "--task", "read_store", "--budget-bytes", "16384")
        self.assertEqual([step["action"] for step in explored["explore"]["steps"][:3]],
                         ["context", "explain", "impact_slice"])
        self.assertTrue(explored["explore"].get("next"))
        self.assertTrue(explored["evidence"])
        self.assertIn("explanation", explored["explore"])
        self.assertNotIn("architecture", self.context())
        compact = self.call("context", "--task", "read_store", "--budget-bytes", "8192",
                            "--architecture", "on")
        self.assertIn("architecture", compact)
        self.assertLessEqual(len(json.dumps(compact).encode()), 8192)
        raw = subprocess.check_output(self.cmd("context", "--task", "read_store", "--budget-bytes", "2048",
                                               "--architecture", "on", "--json"))
        floor = json.loads(raw)
        self.assertIn("architecture", floor)
        self.assertLessEqual(len(raw.rstrip(b"\n")), 2048)
        graph = self.base / "graph.html"
        review = self.base / "review.html"
        self.call("report", "--kind", "graph", "--output", str(graph), "--task", "read_store",
                  "--budget-bytes", "16384")
        self.call("report", "--kind", "review", "--output", str(review))
        html = graph.read_text()
        self.assertIn("pipeline/read_store.cpp", html)
        self.assertIn("<svg", html)
        self.assertIn("data-node", html)
        self.assertIn("data-edge", html)
        self.assertIn("<circle", html)
        self.assertIn("addEventListener", html)
        dashboard = review.read_text()
        self.assertIn(pending["id"], dashboard)
        self.assertIn("pending", dashboard)
        self.assertIn(self.note["lesson"], dashboard)
        self.assertIn(self.note["rationale"], dashboard)
        self.assertIn("data-decision", dashboard)
        self.assertNotIn("approve(", dashboard)
        self.call("report", "--kind", "review", "--output", str(self.root / "inside.html"),
                  error="input_inside_root")
        self.assertEqual(self.call("inspect", "--id", pending["id"])["status"], "pending")


if __name__ == "__main__":
    unittest.main()
