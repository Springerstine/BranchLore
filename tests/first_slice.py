import json
import math
import os
from pathlib import Path
import select
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import unittest

EXE = sys.argv.pop(1)
MODEL = None
if len(sys.argv) > 2 and sys.argv[1] == "--model":
    del sys.argv[1]
    MODEL = sys.argv.pop(1)
HERE = Path(__file__).resolve().parent
CASES = json.loads((HERE.parent / "eval/development.json").read_text())
VERSION = "2025-06-18"


class Slice(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.state = self.base / "state"
        self.root = shutil.copytree(HERE / "fixtures/registry", self.base / "sample")

    def command(self, op, *args):
        return [EXE, op, "--root", str(self.root), "--state-dir", str(self.state), *args]

    def cli(self, op, *args, error=None):
        result = subprocess.run(self.command(op, "--json", *args), capture_output=True,
                                timeout=180 if MODEL and MODEL in args else 10)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
            self.assertEqual(json.loads(result.stderr)["error"], error)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        if "cost" in data:
            self.assertLessEqual(len(result.stdout.rstrip(b"\n")), data["cost"]["limit"])
        return data

    def query(self, task, *args, **kwargs):
        return self.cli("context", "--task", task, "--budget-bytes",
                        str(CASES["budget"]["bytes"]), *args, **kwargs)

    def test_01_cross_file_lookup(self):
        for key in ("lookup", "rename"):
            case = CASES["registry"][key]
            packet = self.query(case["task"])
            self.assertTrue(set(case["paths"]) <= {e["path"] for e in packet["evidence"]})
            self.assertEqual(packet["checks"], [])
            self.assertEqual(packet["decisions"], [])

    def git(self, *args, root=None):
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        return subprocess.check_output(
            ["git", "--no-pager", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
             "-c", "core.hooksPath=/dev/null", *args],
            env=env, cwd=root or self.root, timeout=5, text=True).strip()

    def revisions(self):
        self.git("init", "-q", "--template=", "-b", "main")
        self.git("add", ".")
        self.git("commit", "-qm", "Original registry")
        (self.root / "entries/alpha.txt").write_text("Updated entry\n")
        self.git("commit", "-qam", "Update body")
        self.assertEqual(self.git("rev-list", "--count", "HEAD"), "2")

    def check_span(self, packet, case, replacement=False):
        span = packet["evidence"][0]
        self.assertEqual(span["kind"], "source")
        self.assertEqual(span["path"], case["path"])
        self.assertEqual(span["start"], case["line"])
        self.assertEqual(span["end"], case["line"])
        text = case["replacement" if replacement else "text"]
        self.assertEqual(span["text"], text)
        self.assertEqual((self.root / span["path"]).read_bytes().splitlines()[span["start"] - 1],
                         text.encode())
        return span["handle"]

    def stale(self, *handles):
        args = [item for h in handles for item in ("--handle", h)]
        result = subprocess.run(self.command("expand", "--json", "--budget-bytes", "4096", *args),
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 1, result.stderr)
        packet = json.loads(result.stdout)
        self.assertEqual(packet["errors"], [{"error": "stale_handle", "handle": h} for h in handles])
        self.assertEqual(packet["evidence"], [])

    def registry_flow(self, source):
        case = CASES["registry"]["exact"]
        before = self.cli("index")
        self.assertEqual(before["source"], source)
        initial = self.query(case["task"])
        self.assertEqual(initial["mode"], "lexical_only")
        self.assertEqual(initial["reason"], "model_not_configured")
        handle = self.check_span(initial, case)
        self.check_span(self.cli("expand", "--handle", handle, "--budget-bytes", "4096"), case)
        self.assertEqual(before, self.cli("status"))
        target = self.root / case["path"]
        original = target.read_bytes()
        changed = original.replace(case["text"].encode(), CASES["registry"]["replacement"].encode())
        target.write_bytes(changed)
        updated = self.query(case["task"])
        self.check_span(updated, dict(case, replacement=CASES["registry"]["replacement"]), True)
        self.assertNotEqual(updated["snapshot"], initial["snapshot"])
        self.stale(handle)
        target.write_bytes(original)
        self.assertEqual(self.cli("status")["snapshot"], initial["snapshot"])
        self.stale(handle)
        self.mcp_flow(case, target, changed)

    def test_file_only(self):
        self.git("init", "-q", "--template=", root=self.base)
        (self.base / "outside").write_text("stale outside parent")
        self.registry_flow("files")

    def test_git(self):
        self.revisions()
        history = self.query("entry", "--view", "symbol_history", "--anchor", "entries/alpha.txt")
        self.assertTrue(history["git_history"]["complete"])
        self.assertEqual(history["git_history"]["revisions"][0]["commit"], self.git("rev-parse", "HEAD"))
        self.registry_flow("git")
        dirty = self.cli("status")
        self.git("add", "check.txt")
        self.assertNotEqual(dirty["snapshot"], self.cli("status")["snapshot"])
        staged = self.cli("status")
        self.git("switch", "-qc", "other")
        self.assertNotEqual(staged["snapshot"], self.cli("status")["snapshot"])

    def test_body_edit(self):
        self.root = shutil.copytree(HERE / "fixtures/body-edit", self.base / "body")
        case = CASES["body-edit"]
        handle = self.check_span(self.query(case["task"]), case)
        path = self.root / case["path"]
        stamp = path.stat().st_mtime_ns
        path.write_text(path.read_text().replace(case["text"], case["replacement"]))
        os.utime(path, ns=(stamp, stamp))
        self.check_span(self.query(case["updated_task"]), case, True)
        self.assertEqual(self.query(case["task"])["evidence"], [])
        self.stale(handle)

    def test_isolation_and_eligibility(self):
        self.revisions()
        (self.root / ".gitignore").write_text("ignored.*\ncache/\n**/hidden.txt\n")
        (self.root / ".git/info").mkdir(exist_ok=True)
        (self.root / ".git/info/exclude").write_text("scratch.txt\n")
        for name in ("ignored.txt", "cache/file", "entries/hidden.txt", "hidden.txt", "scratch.txt",
                     ".env", "credentials.json", "secret.key", "build/out", "vendor/item", "a.log"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_text("forbiddenMarker")
        (self.root / "opaque").write_bytes(b"forbiddenMarker\0")
        (self.root / "unrelated.txt").write_text("-----BEGIN PRIVATE KEY-----\nforbiddenMarker")
        sentinel = self.base / "sentinel"
        sentinel.write_text("forbiddenMarker")
        (self.root / "link").symlink_to(sentinel)
        (self.root / "loop").symlink_to(self.base)
        self.assertEqual(self.query("forbiddenMarker")["evidence"], [])
        path = self.root / "unicode.unknown"
        path.write_text('markerOne "caf\u00e9" \U0001f331\n')
        packet = self.query("markerOne")
        self.assertEqual(packet["evidence"][0]["text"], path.read_text().strip())
        first = self.cli("status")
        other = self.base / "another/sample"
        other.mkdir(parents=True)
        self.root = other
        (other / path.name).write_text("markerTwo\n")
        self.assertNotEqual(first["project"], self.cli("status")["project"])
        self.assertEqual(self.query("markerOne")["evidence"], [])
        self.assertEqual(self.query("markerTwo")["evidence"][0]["text"], "markerTwo")
        self.stale(packet["evidence"][0]["handle"], "missing")
        self.assertFalse(self.state.stat().st_mode & 0o077)
        self.state = other / "state"
        self.cli("index", error="state_inside_root")
        self.assertFalse(self.state.exists())

    def test_budget_and_unknowns(self):
        absent = CASES["registry"]["absent"]
        self.assertEqual(self.query(absent["task"])["evidence"], absent["paths"])
        self.assertEqual(self.query(CASES["registry"]["paraphrase"]["task"])["mode"], "lexical_only")
        self.query("   ", error="invalid_task")
        self.query("stale", "--view", "unsupported", error="unsupported_view")
        for cap in ("0", "-1", "1.5", "1048577"):
            self.cli("context", "--task", "entry", "--budget-bytes", cap, error="invalid_budget")
        self.cli("context", "--task", "stale", "--budget-bytes", "10", error="budget_too_small")
        (self.root / "many.weird").write_text('quoted "value" \U0001f331\n' * 24)
        packet = self.cli("context", "--task", "quoted", "--budget-bytes", "1024")
        self.assertGreater(packet["omitted"]["spans"], 0)
        self.assertEqual(len(packet["evidence"]) + packet["omitted"]["spans"], 24)
        (self.root / "long").write_text("X" * 4097)
        self.assertEqual(self.cli("status")["coverage"], {"complete": False, "partial_paths": 1})

    def test_missing_and_invalid_models(self):
        model = self.base / "missing.gguf"
        absent = self.query("stale", "--model", str(model))
        self.assertEqual(absent["reason"], "model_unavailable")
        self.assertEqual(absent["mode"], "lexical_only")
        self.check_span(absent, CASES["registry"]["exact"])
        model.write_bytes(b"not a model")
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], "invalid_gguf")
        model.write_bytes(b"GGUF\x03\0\0\0")
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], "invalid_gguf")
        model.write_bytes(struct.pack("<4sIQQ", b"GGUF", 3, 0, 0).ljust(32, b"\0"))
        expected = "incompatible_model" if self.cli("status")["llama_cpp"] else "llama_backend_not_built"
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], expected)
        self.query("stale", "--model", "relative.gguf", error="invalid_model_path")

    @unittest.skipUnless(MODEL, "no local GGUF supplied")
    def test_real_model(self):
        case = CASES["registry"]["paraphrase"]
        indexed = self.cli("index", "--model", MODEL)
        self.assertEqual(indexed["mode"], "hybrid", indexed)
        answer = self.query(case["task"], "--model", MODEL)
        self.assertEqual(answer["vector_key"], indexed["vector_key"])
        self.assertEqual(answer["evidence"][0]["path"], case["path"])
        self.assertEqual(indexed["generation"], self.cli("status", "--model", MODEL)["generation"])
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            vectors = [v for v, in db.execute("SELECT vec FROM spans")]
            self.assertEqual(len(vectors), indexed["spans"])
            for blob in vectors:
                vector = struct.unpack(f"={len(blob) // 4}f", blob)
                self.assertAlmostEqual(math.hypot(*vector), 1.0, places=5)

    def test_anchor_integrity(self):
        handle = self.check_span(self.query("stale"), CASES["registry"]["exact"])
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            db.execute("UPDATE spans SET body='wrong' WHERE handle=?", (handle,))
        self.cli("expand", "--handle", handle, "--budget-bytes", "4096", error="storage_corrupt")

    def test_newer_schema(self):
        self.cli("index")
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            db.execute("pragma user_version=999")
            self.query("stale", error="unsupported_schema")
            self.assertEqual(db.execute("pragma user_version").fetchone()[0], 999)

    def send(self, method, params, request=True):
        rpc = {"jsonrpc": "2.0", "method": method, "params": params}
        if request:
            self.sequence += 1
            rpc["id"] = self.sequence
        self.server.stdin.write(json.dumps(rpc).encode() + b"\n")
        self.server.stdin.flush()
        if not request:
            return
        self.assertTrue(select.select([self.server.stdout], [], [], 5)[0], method)
        reply = json.loads(self.server.stdout.readline())
        self.assertEqual(reply["jsonrpc"], "2.0")
        self.assertEqual(reply["id"], self.sequence)
        return reply

    def tool(self, name, failed=False, **arguments):
        response = self.send("tools/call", {"name": name, "arguments": dict(arguments, budget=CASES["budget"])})
        self.assertEqual(response["result"]["isError"], failed)
        payload = response["result"]["content"][0]["text"]
        self.assertLessEqual(len(payload.encode()), CASES["budget"]["bytes"])
        self.assertGreater(len(json.dumps(response).encode()), len(payload.encode()))
        return json.loads(payload)

    def mcp_flow(self, case, target, changed):
        self.sequence = 0
        self.server = subprocess.Popen(self.command("mcp"), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, bufsize=0)
        try:
            self.assertEqual(self.send("tools/list", {})["error"]["code"], -32002)
            response = self.send("initialize", {"protocolVersion": VERSION, "capabilities": {},
                                                "clientInfo": {"name": "fixture", "version": "1"}})
            self.assertEqual(response["result"]["protocolVersion"], VERSION)
            self.send("notifications/initialized", {}, False)
            tools = self.send("tools/list", {})["result"]["tools"]
            self.assertEqual({t["name"] for t in tools}, {"context", "expand", "propose"})
            for tool in tools:
                self.assertFalse(tool["inputSchema"]["additionalProperties"])
            proposal = dict(lesson="pending-marker", rationale="demo", scope="registry", anchors=["check.txt"],
                            example="rename", counterexample="edit", rejected_alternative="count")
            result = self.send("tools/call", {"name": "propose", "arguments": proposal})
            pending = json.loads(result["result"]["content"][0]["text"])
            self.assertEqual(pending["status"], "pending")
            self.assertEqual(self.cli("inspect", "--id", pending["id"])["status"], "pending")
            self.assertNotIn("pending-marker", str(self.tool("context", task="stale")))
            with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as lock:
                lock.execute("BEGIN IMMEDIATE")
                call = {"method": "tools/call", "jsonrpc": "2.0", "id": "cancel-me",
                        "params": {"name": "context", "arguments": {"task": "stale", "budget": CASES["budget"]}}}
                self.server.stdin.write(json.dumps(call).encode() + b"\n")
                self.send("notifications/cancelled", {"requestId": "cancel-me"}, False)
                self.assertEqual(self.send("ping", {})["result"], {})
            for key in ("root", "state_dir", "model", "prior_receipt"):
                args = {"task": "stale", "budget": CASES["budget"], key: "forbidden"}
                self.assertEqual(self.send("tools/call", {"name": "context", "arguments": args})
                                 ["error"]["code"], -32602)
            self.assertIn("error", self.send("tools/call", {"name": "approve", "arguments": {}}))
            self.send("notifications/cancelled", {"requestId": "no-such-request"}, False)
            self.assertEqual(self.send("ping", {})["result"], {})
            args = {"task": "stale", "budget": {"bytes": 1}}
            self.assertEqual(self.send("tools/call", {"name": "context", "arguments": args})
                             ["error"]["message"], "budget_too_small")
            before = self.cli("status")
            packet = self.tool("context", task=case["task"])
            handle = self.check_span(packet, case)
            self.check_span(self.tool("expand", handles=[handle]), case)
            self.assertEqual(before, self.cli("status"))
            target.write_bytes(changed)
            update = self.tool("context", task=case["task"])
            current = self.check_span(update, dict(case, replacement=CASES["registry"]["replacement"]), True)
            self.assertNotEqual(packet["snapshot"], update["snapshot"])
            mixed = self.tool("expand", True, handles=[handle, current])
            self.assertEqual(mixed["errors"], [{"handle": handle, "error": "stale_handle"}])
            self.assertEqual(mixed["evidence"], update["evidence"])
            for result in (update, self.query(case["task"])):
                for span in result["evidence"]:
                    span.pop("handle")
                if result is not update:
                    self.assertEqual(result, update)
        finally:
            self.server.stdin.close()
            try:
                self.server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.server.kill()
                self.server.wait()
                raise
            self.assertEqual(self.server.stdout.read(), b"")
            self.assertEqual(self.server.returncode, 0, self.server.stderr.read())
            self.server.stdout.close()
            self.server.stderr.close()


if __name__ == "__main__":
    unittest.main()
