"""Lock the frozen architecture report shape that tests/roadmap.py does not already prove."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

EXE = Path(sys.argv.pop(1)).resolve()

SHAPE = ("version", "subsystems", "documentation", "constraints", "violations", "drift", "gaps")
CONSTRAINT_KINDS = {"documented_reference", "subsystem_membership", "cross_subsystem"}
VIOLATION_KINDS = {"missing_documented_target", "undocumented_cross_subsystem"}
DRIFT_KINDS = {"file_changed", "file_added", "file_removed"}


def write_tree(root):
    files = {
        "pipeline/entry.cpp": "void entry() {\n  mid();\n}\n",
        "pipeline/mid.cpp": "void mid() {\n  leaf();\n}\n",
        "pipeline/leaf.cpp": "void leaf() {\n  read_store();\n}\n",
        "pipeline/read_store.cpp": "void read_store() {\n  int value = 1;\n}\n",
        "decoy/read_store.cpp": "void read_store() {\n  int other = 2;\n}\n",
        "docs/pipeline.md": "pipeline/read_store.cpp stores the reviewed pipeline value.\n",
        "notes.txt": "read_store writes the pipeline value.\n",
        "cluster/a.cpp": "void cluster_a() {\n  cluster_b();\n}\n",
        "other/b.cpp": "void cluster_b() {}\n",
    }
    for path, text in files.items():
        dest = root / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(text, encoding="utf-8")


class ArchitectureReport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = self.base / "source"
        self.root.mkdir()
        self.state = self.base / "state"
        write_tree(self.root)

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

    def architecture(self, *args, budget="16384", task="read_store"):
        packet = self.call("context", "--task", task, "--budget-bytes", budget, "--architecture", "on", *args)
        self.assertIn("architecture", packet)
        return packet, packet["architecture"]

    def test_frozen_shape_and_observations(self):
        self.call("index")
        packet, arch = self.architecture()
        self.assertEqual(arch["version"], 1)
        for key in SHAPE:
            self.assertIn(key, arch)
        for item in arch["subsystems"]:
            self.assertTrue({"name", "files", "symbols"} <= set(item))
            self.assertIsInstance(item["name"], str)
            self.assertIsInstance(item["files"], list)
            self.assertIsInstance(item["symbols"], list)
        pipeline = next(item for item in arch["subsystems"] if item["name"] == "pipeline")
        self.assertIn("pipeline/read_store.cpp", pipeline["files"])
        self.assertIn("read_store", pipeline["symbols"])
        self.assertTrue(any(item.get("path") == "docs/pipeline.md" and
                            item.get("target") == "pipeline/read_store.cpp" and
                            item.get("basis") == "textual"
                            for item in arch["documentation"]))
        kinds = {item.get("kind") for item in arch["constraints"]}
        self.assertTrue(CONSTRAINT_KINDS <= kinds)
        names = {item["name"] for item in arch["subsystems"]}
        self.assertTrue(any(item.get("kind") == "cross_subsystem" and
                            item.get("path") == "cluster/a.cpp" and
                            item.get("target") == "other/b.cpp"
                            for item in arch["constraints"]))
        self.assertTrue(all(item.get("from") in names and item.get("to") in names
                            for item in arch["constraints"] if item.get("kind") == "cross_subsystem"))
        self.assertTrue(any(item.get("kind") == "undocumented_cross_subsystem" and
                            item.get("path") == "cluster/a.cpp" and
                            item.get("target") == "other/b.cpp"
                            for item in arch["violations"]))
        self.assertTrue(all(item.get("kind") in VIOLATION_KINDS for item in arch["violations"]))
        self.assertEqual(arch["drift"], [])
        self.assertIsInstance(arch["gaps"], list)
        self.assertNotIn("proof", json.dumps(arch).lower())
        raw = subprocess.check_output(self.cmd("context", "--task", "read_store", "--architecture", "on"))
        self.assertTrue(raw.endswith(b"\n"))
        self.assertLessEqual(len(raw), 4096)
        self.assertIn("architecture", json.loads(raw))
        self.assertNotIn("architecture", self.call("context", "--task", "read_store", "--budget-bytes", "16384"))

    def test_drift_kinds_and_missing_target(self):
        self.call("index")
        (self.root / "pipeline/read_store.cpp").write_text("void read_store() {\n  int value = 9;\n}\n")
        (self.root / "pipeline/bridge.cpp").write_text("void bridge() {\n  read_store();\n}\n")
        (self.root / "notes.txt").unlink()
        _, drifted = self.architecture()
        kinds = {(item.get("path"), item.get("kind")) for item in drifted["drift"]}
        self.assertIn(("pipeline/read_store.cpp", "file_changed"), kinds)
        self.assertIn(("pipeline/bridge.cpp", "file_added"), kinds)
        self.assertIn(("notes.txt", "file_removed"), kinds)
        self.assertTrue(all(item.get("kind") in DRIFT_KINDS and "path" in item for item in drifted["drift"]))
        (self.root / "pipeline/read_store.cpp").unlink()
        _, broken = self.architecture()
        self.assertTrue(any(item.get("kind") == "missing_documented_target" and
                            item.get("target") == "pipeline/read_store.cpp"
                            for item in broken["violations"]))
        self.assertTrue(any(item.get("path") == "pipeline/read_store.cpp" and
                            item.get("kind") == "file_removed"
                            for item in broken["drift"]))

    def test_trim_omits_from_the_end(self):
        self.call("index")
        _, whole = self.architecture(budget="16384")
        packet, trimmed = self.architecture(budget="2048")
        raw = subprocess.check_output(self.cmd("context", "--task", "read_store",
                                               "--budget-bytes", "2048", "--architecture", "on", "--json"))
        self.assertLessEqual(len(raw.rstrip(b"\n")), 2048)
        omitted = [key for key in trimmed if key.endswith("_omitted")]
        nested = any(key.endswith("_omitted") for item in trimmed["subsystems"] for key in item)
        self.assertTrue(omitted or nested, trimmed)
        for key in ("documentation", "constraints", "subsystems"):
            kept = trimmed[key]
            full = whole[key]
            self.assertEqual(kept, full[:len(kept)])
            if key + "_omitted" in trimmed:
                self.assertEqual(trimmed[key + "_omitted"], len(full) - len(kept))
        violations = trimmed["violations"]
        counted = bool(violations) and all(
            isinstance(item, dict) and "count" in item and "path" not in item for item in violations
        )
        if counted:
            self.assertEqual(sum(item["count"] for item in violations), len(whole["violations"]))
            self.assertEqual(trimmed.get("violations_omitted"), len(whole["violations"]))
        else:
            self.assertEqual(violations, whole["violations"][:len(violations)])
            if "violations_omitted" in trimmed:
                self.assertEqual(trimmed["violations_omitted"], len(whole["violations"]) - len(violations))
        self.assertEqual(packet["architecture"], trimmed)

    def test_architecture_html_stays_outside_the_root(self):
        output = self.base / "architecture.html"
        wrote = self.call("report", "--kind", "architecture", "--output", str(output),
                          "--task", "read_store", "--budget-bytes", "16384")
        self.assertEqual(wrote["kind"], "architecture")
        html = output.read_text(encoding="utf-8")
        self.assertIn("BranchLore architecture report", html)
        self.assertIn("<h2>Architecture</h2>", html)
        self.assertIn("pipeline/read_store.cpp", html)
        self.assertIn("documented_reference", html)
        self.assertFalse((self.root / "architecture.html").exists())
        self.call("report", "--kind", "architecture", "--output", str(self.root / "inside.html"),
                  "--task", "read_store", "--budget-bytes", "16384", error="input_inside_root")


if __name__ == "__main__":
    unittest.main()
