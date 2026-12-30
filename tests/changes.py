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
import time
import unittest

EXE = Path(sys.argv.pop(1)).resolve()


def write_chain(root):
    files = {
        "entry.cpp": "void entry() {\n  mid();\n}\n",
        "mid.cpp": "void mid() {\n  leaf();\n}\n",
        "leaf.cpp": "void leaf() {\n  read_store();\n}\n",
        "read_store.cpp": "void read_store() {\n  int value = 1;\n}\n",
        "decoy.cpp": "void read_store() {\n  int other = 2;\n}\n",
        "notes.txt": "read_store writes the pipeline value.\n",
    }
    for path, text in files.items():
        dest = root / path
        dest.write_text(text, encoding="utf-8")


class Changes(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = self.base / "source"
        self.root.mkdir()
        self.state = self.base / "state"
        write_chain(self.root)
        self.note = dict(
            lesson="Keep pipeline reads on the reviewed store helper",
            rationale="Callers depend on read_store remaining the pipeline source of truth",
            scope="pipeline",
            anchors=["read_store.cpp", "leaf.cpp"],
            example="edit read_store body",
            counterexample="edit decoy only",
            rejected_alternative="treat every read_store spelling as the same function",
        )

    def cmd(self, operation, *args):
        return [str(EXE), operation, "--root", str(self.root), "--state-dir", str(self.state), *args]

    def call(self, operation, *args, error=None):
        result = subprocess.run(self.cmd(operation, *args), capture_output=True, timeout=45)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(json.loads(result.stderr)["error"], error)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        if "cost" in packet:
            self.assertLessEqual(len(result.stdout.rstrip(b"\n")), packet["cost"]["limit"])
        return packet

    def context(self, *args, task="read_store"):
        return self.call("context", "--task", task, "--budget-bytes", "16384", *args)

    def human(self, op, *args):
        if pty is None:
            self.skipTest("interactive confirmation needs a POSIX pseudo-terminal")
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(self.cmd(op, *args), stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE) as child:
                data = b""
                try:
                    deadline = time.monotonic() + 30
                    while b"Confirm: " not in data:
                        left = deadline - time.monotonic()
                        self.assertGreater(left, 0, data)
                        ready = select.select([master], [], [], min(left, 0.025))[0]
                        if ready:
                            chunk = os.read(master, 8192)
                            if not chunk:
                                break
                            data += chunk
                    os.write(master, b"yes\n")
                    out, _ = child.communicate(timeout=30)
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

    def approve(self):
        pending = self.submit("propose", self.note)
        return self.human("review", "--id", pending["id"], "--action", "approve")["id"]

    def import_check(self):
        status = self.call("status")
        report = dict(project=status["project"], snapshot=status["snapshot"], check="pipeline-store",
                      origin="fixture-producer", environment="unit", build="fixture-1", complete=True,
                      outcome="passed", granularity="per_test",
                      evidence=[dict(path="read_store.cpp", line=1)])
        self.submit("import", report)
        return status["snapshot"]

    def test_default_omits_change_packet(self):
        packet = self.context()
        self.assertNotIn("changes", packet)
        self.assertEqual(self.context("--changes", "off")["evidence"], packet["evidence"])
        self.call("context", "--compact", "--task", "read_store", "--changes", "on",
                  error="invalid_arguments")
        self.call("context", "--task", "read_store", "--budget-bytes", "16384", "--changes", "maybe",
                  error="invalid_arguments")

    def test_architecture_makes_room_for_the_change_report(self):
        def write(value):
            for i in range(12):
                (self.root / f"component_number_{i:02}.cpp").write_text(
                    f"int first{i}() {{ return {value if i < 4 else 1}; }}\nint second{i}() {{ return first{i}(); }}\n")
        write(1)
        self.call("index")
        write(2)
        packet = self.call("context", "--task", "read_store", "--budget-bytes", "4096",
                           "--changes", "on", "--architecture", "on")
        if "grammar_unavailable" not in packet["architecture"]["gaps"]:
            self.assertGreater(len(json.dumps(packet["changes"], separators=(",", ":"))), 2048)
        self.assertIn("read_store.cpp", {span["path"] for span in packet["evidence"]})

    def test_change_report_after_edit(self):
        prior = self.call("index")
        self.approve()
        imported = self.import_check()
        self.assertEqual(imported, prior["snapshot"])
        ordinary_before = self.context()
        self.assertNotIn("changes", ordinary_before)
        (self.root / "read_store.cpp").write_text("void read_store() {\n  int value = 9;\n}\n")
        ordinary = self.context()
        explained = self.context("--changes", "on")
        self.assertNotIn("changes", ordinary)
        self.assertEqual(
            [(s["path"], s["start"], s["text"]) for s in ordinary["evidence"]],
            [(s["path"], s["start"], s["text"]) for s in self.context("--changes", "off")["evidence"]],
        )
        report = explained["changes"]
        self.assertEqual(report["prior_snapshot"], prior["snapshot"])
        self.assertEqual(report["snapshot"], explained["snapshot"])
        self.assertNotEqual(report["prior_snapshot"], report["snapshot"])
        changed = {item["path"]: item["status"] for item in report["files"]}
        self.assertEqual(changed.get("read_store.cpp"), "changed")
        self.assertNotIn("decoy.cpp", changed)
        hops = {(item.get("symbol"), item.get("path"), item.get("hop")) for item in report["impact"]}
        self.assertIn(("read_store", "read_store.cpp", 0), hops)
        if "grammar_unavailable" not in report["gaps"] or report["impact"]:
            self.assertTrue(any(item.get("path") == "leaf.cpp" and item.get("hop") == 1
                                for item in report["impact"]))
            self.assertTrue(any(item.get("path") == "mid.cpp" and item.get("hop") == 2
                                for item in report["impact"]))
            self.assertTrue(any(item.get("path") == "entry.cpp" and item.get("hop") == 3
                                for item in report["impact"]))
            lookalikes = [item for item in report["impact"] if item.get("path") == "decoy.cpp"]
            self.assertTrue(lookalikes)
            self.assertTrue(all(item.get("status") in {"ambiguous", "lookalike"} for item in lookalikes))
            self.assertFalse(any(item.get("status") == "resolved" and item.get("path") == "decoy.cpp"
                                 for item in report["impact"]))
            ordinary_paths = {span["path"] for span in ordinary["evidence"]}
            self.assertNotIn("mid.cpp", ordinary_paths)
            self.assertNotIn("entry.cpp", ordinary_paths)
        self.assertTrue(any(item.get("reason") == "stale_snapshot" for item in report["checks"]["stale"]))
        self.assertFalse(any(item.get("snapshot") == explained["snapshot"]
                             for item in report["checks"]["stale"]))
        self.assertFalse(explained["checks"])
        self.assertTrue(any(item.get("status") == "needs_review" for item in report["decisions"]))
        self.assertFalse(explained["decisions"])
        self.assertIn("stale_check_report", report["gaps"])
        self.assertIn("decision_needs_review", report["gaps"])
        self.assertTrue(report["recommendation"]["confident"] is False or
                        "ambiguous" in json.dumps(report["impact"]))


if __name__ == "__main__":
    unittest.main()
