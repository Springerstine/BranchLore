import copy
import json
import os
from pathlib import Path
try:
    import pty
except ImportError:
    pty = None
import select
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

EXE = sys.argv.pop(1)
FIXTURES = Path(__file__).resolve().parent / "fixtures"


class Memory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = shutil.copytree(FIXTURES / "registry", self.base / "source")
        self.state = self.base / "state"
        self.note = dict(lesson="Reconcile the ledger", rationale="Names must agree", scope="registry",
                         anchors=["check.txt", "ledger.txt"], example="rename", counterexample="body edit",
                         rejected_alternative="trust the prose")

    def cmd(self, operation, *args):
        extra = ["--mcp-full"] if operation == "mcp" and "--compact" not in args and "--mcp-full" not in args else []
        return [EXE, operation, "--root", str(self.root), "--state-dir", str(self.state), *extra, *args]

    def call(self, operation, *args, error=None):
        result = subprocess.run(self.cmd(operation, *args), capture_output=True, timeout=15)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(json.loads(result.stderr)["error"], error)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        if "cost" in packet:
            self.assertLessEqual(len(result.stdout.rstrip(b"\n")), packet["cost"]["limit"])
        return packet

    def context(self, *args, task="stale", **kwargs):
        return self.call("context", "--task", task, "--budget-bytes", "8192", *args, **kwargs)

    def human(self, op, *args, before_confirm=None):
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
                    if op == "review":
                        self.assertIn(b'"lesson"', data)
                        self.assertIn(b'"scope"', data)
                    if before_confirm:
                        before_confirm()
                    os.write(master, b"yes\n")
                    out, _ = child.communicate(timeout=30)
                    if before_confirm:
                        self.assertNotEqual(child.returncode, 0)
                        self.assertFalse(out)
                        seen = b""
                        deadline = time.monotonic() + 5
                        while b"snapshot_changed" not in seen:
                            left = deadline - time.monotonic()
                            self.assertGreater(left, 0, seen)
                            ready = select.select([master], [], [], min(left, 0.025))[0]
                            if ready:
                                chunk = os.read(master, 8192)
                                if not chunk:
                                    break
                                seen += chunk
                        self.assertIn(b"snapshot_changed", seen)
                        return
                    self.assertEqual(child.returncode, 0, data)
                    return json.loads(out)
                finally:
                    if child.poll() is None:
                        child.kill()
        finally:
            os.close(slave)
            os.close(master)

    def submit(self, op, content, **kwargs):
        path = self.base / "input.json"
        path.write_text(json.dumps(content))
        return self.call(op, "--input", str(path), **kwargs)

    def approve(self, note=None):
        pending = self.submit("propose", note or self.note)
        return self.human("review", "--id", pending["id"], "--action", "approve")["id"]

    def test_review_and_revocation(self):
        self.submit("propose", dict(self.note, anchors=["../input.json"]), error="blocked_path")
        pending = self.submit("propose", self.note)
        self.assertEqual(pending["status"], "pending")
        self.assertEqual(self.context()["decisions"], [])
        self.call("review", "--id", pending["id"], "--action", "approve", error="interactive_required")
        self.human("review", "--id", pending["id"], "--action", "approve")
        self.human("rebuild")
        self.assertEqual(self.context()["decisions"][0]["id"], pending["id"])
        self.assertEqual(self.context(task="unrelated")["decisions"], [])
        self.assertEqual(self.context("--memory", "off")["decisions"], [])
        self.human("revoke", "--id", pending["id"])
        self.assertFalse(self.context()["decisions"])
        self.assertEqual(self.call("inspect", "--id", pending["id"])["status"], "revoked")

    def test_commit_withholds_and_marks_needs_review(self):
        revision = self.approve()
        self.assertEqual(self.context()["decisions"][0]["id"], revision)
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        def git(*args):
            subprocess.check_output(
                ["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                 "-c", "core.hooksPath=/dev/null", *args], cwd=self.root, env=env)
        git("init", "-q", "-b", "main")
        git("add", ".")
        git("commit", "-qm", "base")
        # Re-approve on the committed lineage so the later commit is the only change.
        pending = self.submit("propose", dict(self.note, lesson="Stay current"))
        self.human("review", "--id", pending["id"], "--action", "approve")
        (self.root / "unrelated.txt").write_text("unrelated\n")
        git("add", "unrelated.txt")
        git("commit", "-qm", "unrelated")
        packet = self.context()
        self.assertFalse(packet["decisions"])
        self.assertTrue(any("commit" in item or "HEAD" in item or "branch" in item
                            for item in packet["unknowns"]))
        inspected = self.call("inspect", "--id", pending["id"])
        self.assertEqual(inspected["status"], "needs_review")
        self.assertEqual(inspected["stored_status"], "approved")
        self.assertIn("commit", inspected["withheld_reason"])
        self.assertGreaterEqual(self.call("status")["withheld_decisions"], 1)
        self.call("review", "--id", pending["id"], "--action", "approve", error="invalid_transition")
        git("reset", "--hard", "HEAD~1")
        restored = self.call("inspect", "--id", pending["id"])
        self.assertEqual(restored["status"], "approved")
        self.assertEqual(restored["stored_status"], "approved")
        self.assertNotIn("withheld_reason", restored)
        self.assertTrue(self.context()["decisions"])
        self.assertEqual(self.context()["decisions"][0]["id"], pending["id"])

    def test_guard_ledger_change_agrees_across_surfaces(self):
        rule = self.guarded()
        revision = self.approve(rule)
        (self.root / "ledger.txt").write_text("alpha\ngamma\n")
        inspected = self.call("inspect", "--id", revision)
        status = self.call("status")
        changed = self.context("--changes", "on")
        reported = next(item for item in changed["changes"]["decisions"] if item["id"] == revision)
        stale = inspected["status"] == "needs_review"
        self.assertEqual(stale, status["withheld_decisions"] > 0)
        self.assertEqual(reported["status"], inspected["status"])
        self.assertEqual(inspected["stored_status"], "approved")
        # An existing guard ledger is re-read, so a content edit is not yet drift.
        self.assertEqual(inspected["status"], "approved")
        self.assertNotIn("withheld_reason", inspected)
        pending = self.submit("propose", self.note)
        (self.root / "ledger.txt").unlink()
        missing = self.call("inspect", "--id", revision)
        self.assertEqual(missing["status"], "needs_review")
        self.assertEqual(missing["stored_status"], "approved")
        self.assertIn("anchor", missing["withheld_reason"])
        self.assertGreaterEqual(self.call("status")["withheld_decisions"], 1)
        listed = {item["id"]: item for item in self.call("inspect")["decisions"]}
        self.assertEqual(listed[pending["id"]]["status"], "pending")
        self.assertNotIn("withheld_reason", listed[pending["id"]])
        self.human("revoke", "--id", revision)
        revoked = self.call("inspect", "--id", revision)
        self.assertEqual(revoked["status"], "revoked")
        self.assertNotIn("withheld_reason", revoked)

    def test_lineage_warning_only_for_relevant_task(self):
        revision = self.approve()
        env_git = ["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                   "-c", "core.hooksPath=/dev/null"]
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        subprocess.check_output(env_git + ["init", "-q", "-b", "main"], cwd=self.root, env=env)
        subprocess.check_output(env_git + ["add", "."], cwd=self.root, env=env)
        subprocess.check_output(env_git + ["commit", "-qm", "base"], cwd=self.root, env=env)
        pending = self.submit("propose", dict(self.note, lesson="Stay current"))
        self.human("review", "--id", pending["id"], "--action", "approve")
        (self.root / "unrelated.txt").write_text("unrelated\n")
        subprocess.check_output(env_git + ["add", "unrelated.txt"], cwd=self.root, env=env)
        subprocess.check_output(env_git + ["commit", "-qm", "next"], cwd=self.root, env=env)
        unrelated = self.context(task="unrelated")
        self.assertFalse(unrelated["decisions"])
        self.assertFalse(any("HEAD" in item or "branch" in item for item in unrelated["unknowns"]))
        relevant = self.context(task="registry")
        self.assertTrue(any("HEAD" in item or "branch" in item for item in relevant["unknowns"]))
        self.assertGreaterEqual(self.call("status")["withheld_decisions"], 1)
        self.assertEqual(self.call("inspect", "--id", pending["id"])["status"], "needs_review")
        self.assertTrue(revision)

    def test_supersession(self):
        original = self.approve()
        revised = self.submit("propose", dict(self.note, lesson="Read both sets", supersedes=original))
        self.assertEqual(self.context()["decisions"][0]["id"], original)
        self.human("review", "--id", revised["id"], "--action", "approve")
        self.assertEqual(self.context()["decisions"][0]["id"], revised["id"])
        self.assertEqual(self.call("inspect", "--id", original)["status"], "superseded")
        self.call("purge", error="interactive_required")
        before = self.call("status")
        self.human("purge")
        self.assertNotEqual(before["project"], self.call("status")["project"])
        self.assertFalse(self.call("inspect")["decisions"])

    def report(self):
        status = self.call("status")
        return dict(project=status["project"], snapshot=status["snapshot"], check="registry-validation",
                    origin="operator-fixture", environment="unit", build="fixture-1", complete=True,
                    outcome="failed", granularity="per_test", evidence=[dict(path="check.txt", line=2)])

    def test_import(self):
        report = self.report()
        for change in (dict(snapshot="stale"), dict(project="foreign"), dict(evidence=[dict(path="../x", line=1)]),
                       dict(origin=""), dict(outcome="unknown"), dict(extra=True)):
            self.submit("import", dict(report, **change), error="invalid_report")
        self.approve()
        self.submit("import", report)
        packet = self.context()
        self.assertEqual(packet["checks"][0]["outcome"], "failed")
        self.assertTrue(packet["conflicts"])
        self.assertEqual(self.context("--traces", "on")["checks"][0]["evidence"][0]["line"], 2)
        (self.root / "entries/new.txt").write_text("new\n")
        self.assertFalse(self.context()["checks"])

    def test_trace_granularity(self):
        report = self.report()
        self.submit("import", dict(report, complete=False, outcome="passed"))
        self.assertFalse(self.context()["checks"])
        common = dict(path="check.txt", line=2)
        specific = dict(path="ledger.txt", line=1)
        self.submit("import", dict(report, check="first", evidence=[common, specific]))
        self.submit("import", dict(report, check="second", granularity="call_edge",
                                   evidence=[common, dict(path="note.txt", line=1)]))
        self.submit("import", dict(report, check="broad", granularity="aggregate",
                                   evidence=[common, dict(path="entries/beta.txt", line=1)]))
        packet = self.context("--traces", "on")
        self.assertEqual({item["granularity"] for item in packet["checks"]},
                         {"per_test", "call_edge", "aggregate"})
        paths = [s["path"] for s in packet["evidence"]]
        self.assertLess(paths.index("ledger.txt"), paths.index("check.txt"))
        self.assertNotIn("entries/beta.txt", paths)
        self.assertEqual(self.context()["evidence"][0]["path"], "check.txt")

    def test_bound_external_resolution(self):
        caller = self.root / "app.js"
        caller.write_text("tune();\n")
        (self.root / "lib.js").write_text("function tune() {}\n")
        status = self.call("status")
        data = dict(project=status["project"], snapshot=status["snapshot"], producer="local-index",
                    calls=[dict(path="app.js", line=1, symbol="tune", target="lib.js", target_line=1)])
        self.submit("import", dict(data, snapshot="foreign"), error="invalid_report")
        self.submit("import", data)
        graph = self.context("--view", "impact_slice", task="tune")["structure"]
        if "grammar_unavailable" not in graph["gaps"]:
            self.assertTrue(any(r["basis"] == "resolved" for r in graph["relationships"]))
        caller.write_text("// shifted\ntune();\n")
        graph = self.context("--view", "impact_slice", task="tune")["structure"]
        self.assertFalse(any(r["basis"] == "resolved" for r in graph["relationships"]))

    def test_branch_and_rollback(self):
        def git(*args):
            env = {"HOME": str(self.base), "PATH": os.environ["PATH"],
                   "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
            subprocess.run(["git", "-c", "core.hooksPath=/dev/null", "-c", "user.name=Test",
                            "-c", "user.email=test@example.invalid", *args], check=True,
                           env=env, cwd=self.root, timeout=5)
        git("init", "-q", "--template=", "-b", "main")
        git("add", ".")
        git("commit", "-qm", "base")
        self.approve()
        self.assertTrue(self.context()["decisions"])
        git("switch", "-qc", "other")
        self.assertFalse(self.context()["decisions"])
        (self.root / "ledger.txt").write_text("diverged\n")
        git("commit", "-qam", "other")
        git("switch", "-q", "main")
        self.assertTrue(self.context()["decisions"])
        old = self.call("status")
        (self.root / "extra.txt").write_text("new_item\n")
        self.call("context", "--task", "new_item", "--budget-bytes", "1", error="budget_too_small")
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            self.assertEqual(db.execute("SELECT generation FROM meta").fetchone()[0], old["generation"])
        self.assertEqual(self.context(task="new_item")["evidence"][0]["path"], "extra.txt")

    def test_source_changed_during_publication(self):
        pending = self.submit("propose", self.note)
        path = self.root / "entries/alpha.txt"
        original = path.read_bytes()
        stamp = path.stat().st_mtime_ns

        def same_metadata_edit():
            path.write_bytes(b"X" + original[1:])
            os.utime(path, ns=(stamp, stamp))

        extra = self.root / "entries/gamma.txt"
        changes = {
            "same size and timestamp": same_metadata_edit,
            "rename": lambda: path.rename(extra),
            "delete": extra.unlink,
            "add": lambda: extra.write_text("new entry\n"),
            "excluded": lambda: os.link(extra, self.base / "other-link"),
            "partial": lambda: path.write_bytes(b"x" * (4 * 1024 * 1024 + 1)),
        }
        for name, change in changes.items():
            with self.subTest(name=name):
                self.human("review", "--id", pending["id"], "--action", "approve", before_confirm=change)
                self.assertEqual(self.call("inspect", "--id", pending["id"])["status"], "pending")

    def test_rejection_and_drift(self):
        pending = self.submit("propose", self.note)
        (self.root / "check.txt").write_text("stale = something_else\n")
        self.call("review", "--id", pending["id"], "--action", "approve", error="proposal_changed")
        self.human("review", "--id", pending["id"], "--action", "reject")
        self.assertFalse(self.context()["decisions"])
        self.call("review", "--id", pending["id"], "--action", "approve", error="invalid_transition")

    def test_incremental_equivalence(self):
        def semantic(packet):
            return [(s["path"], s["text"], s["start"]) for s in packet["evidence"]]
        self.assertFalse(self.context(task="new_call")["evidence"])
        path = self.root / "call.cpp"
        path.write_text("void run() { new_call(); }\n")
        self.assertEqual(self.call("status")["changed_files"], 1)
        after = self.context(task="new_call")
        self.assertEqual(semantic(after)[0][0], "call.cpp")
        self.human("rebuild")
        self.assertEqual(semantic(after), semantic(self.context(task="new_call")))
        path.write_text("\nvoid run() { new_call(); }\n")
        self.assertEqual(semantic(self.context(task="new_call"))[0][2], 2)
        path.unlink()
        self.assertFalse(self.context(task="new_call")["evidence"])

    def guarded(self):
        return json.loads((FIXTURES.parents[1] / "eval/registry-proposal.json").read_text())

    def test_contrast(self):
        rule = self.guarded()
        self.submit("propose", dict(rule, example=rule["counterexample"]), error="invalid_contrast")
        self.approve(rule)
        args = ["--contrast", "on"]
        self.assertFalse(self.context(*args)["decisions"])
        beta = self.root / "entries/beta.txt"
        beta.write_text("body\n")
        self.assertFalse(self.context(*args)["decisions"])
        change = json.dumps({"from": "entries/beta.txt", "to": "entries/gamma.txt"})
        planned = self.context(*args, "--proposed-changes", change)
        self.assertTrue(planned["hypothetical"])
        self.assertTrue(beta.exists())
        beta.rename(self.root / "entries/gamma.txt")
        self.assertTrue(self.context()["decisions"])
        actual = self.context(*args)
        self.assertEqual(actual["decisions"][0]["difference"], {"missing": ["gamma"], "stale": ["beta"]})
        self.assertEqual(actual["decisions"], planned["decisions"])
        self.assertIn("ledger.txt", {s["path"] for s in actual["evidence"]})
        (self.root / "ledger.txt").write_text("alpha\ngamma\n")
        self.assertFalse(self.context(*args)["decisions"])
        (self.root / "check.txt").write_text("stale = deprecated\n")
        withheld = self.context(*args)
        self.assertFalse(withheld["decisions"])
        self.assertIn("changed", str(withheld["unknowns"]))
        self.assertEqual(withheld, self.context(*args))
        self.assertEqual(self.call("inspect")["decisions"][0]["status"], "needs_review")

    def test_stored_needs_review_and_drifted_pending_omit_withheld_reason(self):
        revision = self.approve()
        (self.root / "check.txt").write_text("stale = changed_anchor\n")
        first = self.call("inspect", "--id", revision)
        self.assertEqual(first["status"], "needs_review")
        stored = self.call("inspect", "--id", revision)
        self.assertEqual(stored["stored_status"], "needs_review")
        self.assertEqual(stored["status"], "needs_review")
        self.assertNotIn("withheld_reason", stored)
        pending = self.submit("propose", dict(self.note, lesson="Still pending after drift"))
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        def git(*args):
            subprocess.check_output(
                ["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                 "-c", "core.hooksPath=/dev/null", *args], cwd=self.root, env=env)
        git("init", "-q", "-b", "main")
        git("add", ".")
        git("commit", "-qm", "drift pending")
        inspected = self.call("inspect", "--id", pending["id"])
        self.assertEqual(inspected["status"], "pending")
        self.assertEqual(inspected["stored_status"], "pending")
        self.assertNotIn("withheld_reason", inspected)
        listed = {item["id"]: item for item in self.call("inspect")["decisions"]}
        self.assertEqual(listed[pending["id"]]["status"], "pending")
        self.assertNotIn("withheld_reason", listed[pending["id"]])
        self.assertNotIn("withheld_reason", listed[revision])

    def test_disputed_contrasts(self):
        self.approve(self.guarded())
        self.approve(dict(self.guarded(), lesson="Consult a maintainer instead"))
        (self.root / "entries/beta.txt").rename(self.root / "entries/new.txt")
        result = self.context("--contrast", "on")
        self.assertFalse(result["decisions"])
        self.assertIn("Competing", str(result["unknowns"]))

    def test_delta(self):
        revision = self.approve()
        options = ["--delta", "on"]
        before = self.context(*options)
        self.human("revoke", "--id", revision)
        (self.root / "check.txt").write_text("\n\nstale = listed_names - present_names\n")
        delta = self.context(*options, "--prior-receipt", before["receipt"])
        self.assertEqual(delta["type"], "delta")
        self.assertIn("retract", [op["op"] for op in delta["operations"]])
        self.assertIn("citation", [op["op"] for op in delta["operations"]])
        reconstructed = apply_delta(before, delta)
        self.assertEqual(reconstructed, self.context())
        self.assertIn("evidence", self.context(*options, "--prior-receipt", "unknown"))
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            db.execute("UPDATE receipts SET expires=0")
        self.assertIn("evidence", self.context(*options, "--prior-receipt", before["receipt"]))

    def delta_at(self, budget, *flags, server=False):
        """The size and type of the answer after every row changed, newline included."""
        def write(value):
            for i in range(24):
                (self.root / f"part_{i}.cpp").write_text(f"int marker_{i} = {value};\n")

        shutil.rmtree(self.root)
        self.root.mkdir()
        shutil.rmtree(self.state, ignore_errors=True)
        write(1)
        if server:
            return self.served_delta(budget, write)
        query = self.cmd("context", "--task", "marker", "--budget-bytes", str(budget), "--delta", "on", *flags)
        receipt = json.loads(subprocess.run(query, capture_output=True, check=True, timeout=15).stdout)["receipt"]
        write(2)
        output = subprocess.run([*query, "--prior-receipt", receipt], capture_output=True, check=True,
                                timeout=15).stdout
        return len(output), json.loads(output).get("type", "full")

    def served_delta(self, budget, write):
        with subprocess.Popen(self.cmd("mcp", "--delta", "on"), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              text=True) as server:
            def send(method, params, number=None):
                message = {"jsonrpc": "2.0", "method": method, "params": params}
                if number:
                    message["id"] = number
                server.stdin.write(json.dumps(message) + "\n")
                server.stdin.flush()
                return json.loads(server.stdout.readline())["result"] if number else None

            def context(number, **extra):
                arguments = {"task": "marker", "budget": {"bytes": budget}, **extra}
                return send("tools/call", {"name": "context", "arguments": arguments}, number)["content"][0]["text"]

            send("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                "clientInfo": {"name": "test", "version": "1"}}, 1)
            send("notifications/initialized", {})
            receipt = json.loads(context(2))["receipt"]
            write(2)
            text = context(3, prior_receipt=receipt)
            server.stdin.close()
            server.wait(timeout=15)
        return len(text.encode()) + 1, json.loads(text).get("type", "full")

    def test_delta_budget_boundary(self):
        cases = {
            "plain": [], "contrast": ["--contrast", "on"], "memory": ["--memory", "off"],
            "traces": ["--traces", "on"], "graph": ["--graph", "on"], "task_map": ["--task-map", "on"],
            "hops": ["--impact-hops", "3"], "changes": ["--changes", "on"], "architecture": ["--architecture", "on"],
            "bm25": ["--retrieval", "bm25"], "impact": ["--view", "impact_slice"], "repo_map": ["--view", "repo_map"],
            "history": ["--view", "symbol_history"], "phase": ["--phase", "edit"], "anchor": ["--anchor", "part_3.cpp"],
            "proposed": ["--proposed-changes", '{"from":"part_3.cpp","to":"moved.cpp"}'], "mcp": None,
        }
        for name, flags in cases.items():
            with self.subTest(name):
                server = flags is None
                flags = flags or []
                whole, kind = self.delta_at(9999, *flags, server=server)
                self.assertEqual(kind, "delta")
                length = whole - 1  # without the newline
                self.assertGreater(length, 1000)
                # The full packet is shorter here, so it is the answer when the delta does not fit.
                for budget, expected in ((length - 1, "full"), (length, "full"), (length + 1, "delta")):
                    size, kind = self.delta_at(budget, *flags, server=server)
                    self.assertLessEqual(size, budget)
                    self.assertEqual(kind, expected, budget)
                    if kind == "delta":
                        self.assertEqual(size, budget)

    def test_delta_supersession(self):
        revision = self.approve()
        before = self.context("--delta", "on")
        self.approve(dict(self.note, lesson="New interpretation", supersedes=revision))
        delta = self.context("--delta", "on", "--prior-receipt", before["receipt"])
        self.assertEqual([o["op"] for o in delta["operations"] if o["field"] == "decisions"], ["retract", "add"])
        self.assertEqual(apply_delta(before, delta), self.context())

    def test_withhold_incomplete_set(self):
        self.approve(self.guarded())
        (self.root / ".gitignore").write_text("entries/beta.txt\n")
        packet = self.context("--contrast", "on")
        self.assertFalse(packet["decisions"])
        self.assertIn("withheld", str(packet["unknowns"]))

    def test_delta_negative_dependencies_and_foreign_receipt(self):
        def query(*flags):
            return self.context("--delta", "on", *flags, task="new_symbol")
        before = query()
        self.assertFalse(before["evidence"])
        path = self.root / "new.unknown"
        path.write_text("new_symbol\n")
        added = query("--prior-receipt", before["receipt"])
        self.assertEqual(apply_delta(before, added), self.context(task="new_symbol"))
        next_packet = query()
        path.write_text("new_symbol was updated\n")
        replaced = query("--prior-receipt", next_packet["receipt"])
        self.assertEqual(apply_delta(next_packet, replaced), self.context(task="new_symbol"))
        self.root = shutil.copytree(self.root, self.base / "another/source")
        self.assertIn("evidence", query("--prior-receipt", before["receipt"]))


def apply_delta(packet, delta):
    packet = copy.deepcopy(packet)
    packet.pop("receipt")
    for op in delta["operations"]:
        key = op["field"]
        if "index" not in op:
            if op["op"] == "retract":
                del packet[key]
            else:
                packet[key] = op["value"]
        elif op["op"] == "retract":
            packet[key].pop(op["index"])
        elif op["op"] == "add":
            packet[key].insert(op["index"], op["value"])
        elif op["op"] == "citation":
            packet[key][op["index"]].update(op["value"])
        else:
            packet[key][op["index"]] = op["value"]
    return packet


if __name__ == "__main__":
    unittest.main()
