#!/usr/bin/env python3
"""Hybrid search offline: a stand-in model for tests ranks by meaning, and the real program does not know it."""
import json
import sqlite3
import sys
import unittest
from pathlib import Path

STUB = Path(sys.argv.pop(2)).resolve() if len(sys.argv) > 2 and not sys.argv[2].startswith("-") else None
from support import EXE, ProjectTest  # noqa: E402

MODEL = "STUB EMBEDDER\ncar vehicle automobile\nstop halt brake\nlogin authenticate signin credentials\n"


class Hybrid(ProjectTest):
    exe = STUB

    def setUp(self):
        super().setUp()
        self.model = self.base / "stub.model"
        self.model.write_text(MODEL)
        self.write("brakes.py", "def halt(automobile):\n    automobile.pressure = 9\n")
        self.write("session.py", "def authenticate(user):\n    return user.token\n")
        self.write("notes.txt", "Nothing to do with it.\n")

    def paths(self, *flags, task="stop the car", **options):
        packet = self.cli("context", "--task", task, *flags, **options)
        return packet, list(dict.fromkeys(e["path"] for e in packet["evidence"]))

    def test_without_a_model_search_is_lexical_and_says_so(self):
        packet, paths = self.paths()
        self.assertEqual((packet["mode"], packet["reason"], paths), ("lexical_only", "model_not_configured", []))
        self.assertIn("--model", packet["remediation"])
        for retrieval in ("hybrid", "dense"):
            packet, _ = self.paths("--retrieval", retrieval)
            self.assertEqual((packet["mode"], packet["reason"]), ("lexical_only", "model_not_configured"))
        packet, _ = self.paths("--model", str(self.base / "missing"))
        self.assertEqual((packet["mode"], packet["reason"]), ("lexical_only", "model_unavailable"))

    def test_meaning_finds_what_words_do_not(self):
        for retrieval in ("hybrid", "dense"):
            packet, paths = self.paths("--model", str(self.model), "--retrieval", retrieval)
            self.assertEqual((packet["mode"], paths[0]), ("hybrid", "brakes.py"))
            self.assertIn("vector_key", packet)
        packet, paths = self.paths("--model", str(self.model), "--retrieval", "bm25")
        self.assertEqual((packet["mode"], paths), ("lexical_only", []))

    def test_an_exact_name_stays_first(self):
        self.write("exact.py", "def halt_automobile_now():\n    return 1\n")
        _, paths = self.paths("--model", str(self.model), task="halt_automobile_now")
        self.assertEqual(paths[0], "exact.py")

    def test_ranks_by_words_and_by_meaning_are_combined(self):
        # One file has the most words of the question, one only its meaning, and one some of both.
        self.write("a_word.py", "def stop_quickly():\n    return 1\n")
        self.write("z_both.py", "def slow_down(vehicle):\n    vehicle.stop()\n")
        task = "stop the car quickly"
        _, lexical = self.paths(task=task)
        self.assertEqual(lexical, ["a_word.py", "z_both.py"])
        _, paths = self.paths("--model", str(self.model), task=task)
        self.assertEqual(paths, ["z_both.py", "a_word.py", "brakes.py"])

    def test_the_answer_is_the_same_every_time(self):
        self.write("z_both.py", "def stop(vehicle):\n    return vehicle\n")
        def shape():
            packet, _ = self.paths("--model", str(self.model))
            return [(e["path"], e["start"], e["text"]) for e in packet["evidence"]]
        self.assertEqual(shape(), shape())

    def test_mcp_uses_the_model_of_the_server(self):
        packet = self.call("context", "--model", str(self.model), task="stop the car")
        self.assertEqual((packet["mode"], packet["evidence"][0]["path"]), ("hybrid", "brakes.py"))
        packet = self.call("context", "--model", str(self.model), task="stop the car", retrieval="bm25")
        self.assertEqual(packet["mode"], "lexical_only")
        packet = self.call("context", task="stop the car", retrieval="hybrid")
        self.assertEqual((packet["mode"], packet["reason"]), ("lexical_only", "model_not_configured"))

    def test_an_unexpected_fault_ends_only_the_request(self):
        def ask(task="stop the car", **more):
            return "tools/call", {"name": "context", "arguments": {"task": task, **more}}
        def stored():
            db = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
            try:
                return db.execute("SELECT path FROM docs ORDER BY path").fetchall()
            finally:
                db.close()
        flags = ("--model", str(self.model))
        paths = self.paths(*flags)[1]
        self.assertEqual(paths[0], "brakes.py")
        before = stored()
        for fault in ("raise_out_of_range", "raise_bad_alloc"):
            with self.subTest(fault):
                # In the question, and then in a new file, which is found while the index is being written.
                self.write("a_new.py", "def first():\n    return 1\n")
                bad, good, listed = self.session([ask(fault), ask(), ("tools/list", {})], *flags)
                self.assertEqual((bad["error"]["code"], bad["error"]["data"]["error"]), (-32603, "internal_error"))
                self.assertEqual(json.loads(good["result"]["content"][0]["text"])["evidence"][0]["path"], "brakes.py")
                self.assertIn("tools", listed["result"])
                (self.root / "a_new.py").unlink()
                self.assertEqual(self.paths(*flags)[1][0], "brakes.py")
                self.write("z_new.py", f"def {fault}():\n    return 1\n")
                replies = self.session([ask(), ask(), ask(retrieval="bm25")], *flags)
                for reply in replies[:2]:
                    self.assertEqual(reply["error"]["data"]["error"], "internal_error")
                for text in (json.dumps(bad), json.dumps(replies[:2]), json.dumps(self.cli("context", "--task", "stop", *flags, error="internal_error"))):
                    for private in ("PRIVATE", fault, "z_new", str(self.root), str(self.state)):
                        self.assertNotIn(private, text)
                (self.root / "z_new.py").unlink()
                self.assertEqual(self.paths(*flags)[1], paths)
                self.assertEqual(stored(), before)

    def test_the_program_itself_does_not_know_the_stub(self):
        self.assertNotIn(b"STUB EMBEDDER", EXE.read_bytes())
        self.assertIn(b"STUB EMBEDDER", STUB.read_bytes())
        self.exe = EXE
        packet, paths = self.paths("--model", str(self.model))
        self.assertEqual((packet["mode"], packet["reason"], paths), ("lexical_only", "invalid_gguf", []))


if __name__ == "__main__":
    unittest.main()
