"""A junction must not redirect a directory that is already open, or a path that is already a junction."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

EXE = sys.argv.pop(1)
INSIDE = "INSIDE_MARKER_71c2"
OUTSIDE = "OUTSIDE_JUNCTION_MARKER_71c2"


@unittest.skipUnless(os.name == "nt", "the junction race is a Windows path lookup")
class JunctionRace(unittest.TestCase):
    def setUp(self):
        self.base = Path(tempfile.mkdtemp(prefix="branchlore-junction-"))
        self.root = self.base / "root"
        self.state = self.base / "state"
        self.held = self.root / "held"
        self.outside = self.base / "outside"
        self.held.mkdir(parents=True)
        self.outside.mkdir()
        (self.held / "inside.py").write_text(f"def inside_only():\n    return '{INSIDE}'\n", encoding="utf-8")
        (self.outside / "inside.py").write_text(f"def outside_only():\n    return '{OUTSIDE}'\n", encoding="utf-8")
        self.ready = self.base / "ready"
        self.go = self.base / "go"
        self.done = self.base / "done"
        self.restored = self.base / "restored"

    def tearDown(self):
        self.drop_junction(self.root / "held")
        for path in sorted(self.base.rglob("*"), reverse=True):
            if path.is_junction() or path.is_symlink():
                self.drop_junction(path)
            elif path.is_file():
                path.unlink()
            elif path.is_dir():
                path.rmdir()
        if self.base.exists():
            self.base.rmdir()

    def drop_junction(self, path):
        if path.exists() and path.is_junction():
            path.rmdir()

    def command(self, op, *args):
        return [EXE, op, "--root", str(self.root), "--state-dir", str(self.state), *args]

    def run_ok(self, op, *args):
        result = subprocess.run(self.command(op, *args), capture_output=True, timeout=30,
                                env=dict(os.environ, PYTHONUTF8="1"))
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        text = result.stdout.decode()
        self.assertNotIn(OUTSIDE, text)
        self.assertNotIn(OUTSIDE, result.stderr.decode())
        return json.loads(text)

    def wait_for(self, path, child, label):
        deadline = time.time() + 20
        while not path.exists():
            if child.poll() is not None:
                out, err = child.communicate()
                self.fail(f"{label} ended early:\n{err.decode()}\n{out.decode()}")
            if time.time() > deadline:
                child.kill()
                self.fail(f"{label} did not reach {path.name}")
            time.sleep(0.05)

    def swap_during(self, op, *args):
        for path in (self.ready, self.go, self.done, self.restored):
            if path.exists():
                path.unlink()
        env = dict(os.environ, BRANCHLORE_TEST_OPENED_DIR="held",
                   BRANCHLORE_TEST_READY=str(self.ready), BRANCHLORE_TEST_GO=str(self.go),
                   BRANCHLORE_TEST_DONE=str(self.done), BRANCHLORE_TEST_RESTORED=str(self.restored),
                   PYTHONUTF8="1")
        child = subprocess.Popen(self.command(op, *args), stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        self.wait_for(self.ready, child, op)
        moved = self.root / "held-real"
        self.held.rename(moved)
        made = subprocess.run(["cmd", "/c", "mklink", "/J", str(self.held), str(self.outside)],
                              capture_output=True, text=True)
        self.assertEqual(made.returncode, 0, made.stdout + made.stderr)
        self.go.write_text("go\n", encoding="utf-8")
        # The child lookups run while the junction is in place. The path is put back
        # only after that directory walk finishes, so the verify walk can open the root again.
        self.wait_for(self.done, child, op)
        self.held.rmdir()
        moved.rename(self.held)
        self.restored.write_text("restored\n", encoding="utf-8")
        out, err = child.communicate(timeout=30)
        self.assertEqual(child.returncode, 0, err.decode())
        text = out.decode()
        self.assertNotIn(OUTSIDE, text)
        self.assertNotIn(OUTSIDE, err.decode())
        return json.loads(text)

    def test_junction_already_in_place_is_refused(self):
        moved = self.base / "held-real"
        self.held.rename(moved)
        made = subprocess.run(["cmd", "/c", "mklink", "/J", str(self.held), str(self.outside)],
                              capture_output=True, text=True)
        self.assertEqual(made.returncode, 0, made.stdout + made.stderr)
        status = self.run_ok("status")
        self.assertEqual(status["indexed"], 0)
        sliced = subprocess.run(self.command("slice", "--path", "held/inside.py"), capture_output=True, timeout=30,
                                env=dict(os.environ, PYTHONUTF8="1"))
        self.assertNotEqual(sliced.returncode, 0)
        self.assertNotIn(OUTSIDE, sliced.stdout.decode())
        self.assertNotIn(OUTSIDE, sliced.stderr.decode())
        reached = subprocess.run(self.command("impact", "--symbol", "outside_only"), capture_output=True, timeout=30,
                                 env=dict(os.environ, PYTHONUTF8="1"))
        self.assertNotIn(OUTSIDE, reached.stdout.decode())
        self.assertNotIn(OUTSIDE, reached.stderr.decode())
        stored = b"".join(path.read_bytes() for path in self.state.rglob("*") if path.is_file())
        self.assertNotIn(OUTSIDE.encode(), stored)
        self.assertNotIn(INSIDE.encode(), stored)

    def test_status_slice_and_impact_keep_the_opened_directory(self):
        status = self.swap_during("status")
        self.assertGreaterEqual(status["indexed"], 1)
        stored = b"".join(path.read_bytes() for path in self.state.rglob("*") if path.is_file())
        self.assertNotIn(OUTSIDE.encode(), stored)
        seen = self.run_ok("slice", "--path", "held/inside.py", "--line", "1", "--end-line", "2")
        self.assertIn(INSIDE, json.dumps(seen))

        sliced = self.swap_during("slice", "--path", "held/inside.py", "--line", "1", "--end-line", "2")
        self.assertIn(INSIDE, json.dumps(sliced))
        reached = self.swap_during("impact", "--symbol", "inside_only")
        self.assertEqual(reached["symbol"], "inside_only")
        self.assertEqual(reached["path"], "held/inside.py")
        self.assertNotIn("outside_only", json.dumps(reached))
        body = self.run_ok("slice", "--path", "held/inside.py", "--line", "1", "--end-line", "2")
        self.assertIn(INSIDE, json.dumps(body))
        stored = b"".join(path.read_bytes() for path in self.state.rglob("*") if path.is_file())
        self.assertNotIn(OUTSIDE.encode(), stored)


if __name__ == "__main__":
    unittest.main()
