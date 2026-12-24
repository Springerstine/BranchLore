import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest


EXE = Path(sys.argv.pop(1)).resolve()


class Structure(unittest.TestCase):
    def setUp(self):
        private = tempfile.TemporaryDirectory(dir=Path.cwd())
        self.addCleanup(private.cleanup)
        self.base = Path(private.name)
        self.root = self.base / "source"
        self.root.mkdir()
        self.env = None

    def write(self, path, text):
        dest = self.root / path
        dest.parent.mkdir(exist_ok=True, parents=True)
        dest.write_text(text, encoding="utf-8")

    def query(self, task, *anchors, view="impact_slice", state="state", graph=None, to=None):
        command = [EXE, "context", "--root", self.root, "--state-dir", self.base / state,
                   "--view", view, "--task", task, "--budget-bytes", "16384", "--json"]
        for path in anchors:
            command.extend(["--anchor", path])
        if graph:
            command.extend(["--graph", graph])
        if to:
            command.extend(["--to", to])
        result = subprocess.run(command, capture_output=True, timeout=30 if self.env else 15, env=self.env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertLessEqual(len(result.stdout.rstrip(b"\n")), 16384)
        packet = json.loads(result.stdout)
        for span in packet["evidence"]:
            lines = (self.root / span["path"]).read_text().splitlines()
            self.assertEqual(lines[span["start"] - 1], span["text"])
        return packet

    def test_directed_path_and_explanation(self):
        self.write("start.cpp", "void start() {\n  first();\n}\nvoid unrelated() { end(); }\n")
        self.write("lib.cpp", "void first() { second(); }\nvoid second() { first(); end(); }\n")
        self.write("end.cpp", "void end() {}\n")
        def route(a, b):
            return self.query(a, view="path", to=b)["structure"]
        data = route("start", "end")
        if "grammar_unavailable" in data["gaps"] and not data["relationships"]:
            self.assertEqual(data["result"], "unknown")
            return
        if "grammar_unavailable" in data["gaps"]:
            self.assertFalse(any(r.get("basis") == "resolved" for r in data["relationships"]))
            return
        self.assertEqual(data["result"], "candidate")
        self.assertEqual([(r["caller"], r["symbol"], r["line"], r["status"])
                          for r in data["relationships"]],
                         [("start", "first", 2, "name_only"), ("first", "second", 1, "name_only"),
                          ("second", "end", 2, "name_only")])
        self.assertEqual(route("end", "start")["result"], "unknown")
        explanation = self.query("first", view="explain")["structure"]
        self.assertTrue(any(r.get("caller") == "start" for r in explanation["relationships"]))
        self.assertTrue(any(r.get("caller") == "first" for r in explanation["relationships"]))
        self.write("other.cpp", "void second() {}\n")
        self.assertEqual(route("start", "end")["result"], "unknown")
        ambiguous = route("second", "end")
        self.assertEqual(ambiguous["result"], "ambiguous")
        self.assertEqual({r["path"] for r in ambiguous["relationships"]}, {"lib.cpp", "other.cpp"})

    def test_language_map_and_manifest_data(self):
        self.write("lib.c", "int tune(void) { return 9; }\n")
        self.write("app.cpp", "int play() { return tune(); }\n")
        self.write("tone.rb", "def tone\n  8\nend\n")
        self.write("tone.js", "export function chord() { return 4; }\n")
        self.write("main.js", "import {chord} from './tone.js';\nchord();\n")
        self.write("CMakeLists.txt", "add_executable(player\n  app.cpp lib.c)\n"
                   "add_test(NAME smoke COMMAND player)\n")
        self.write("package.json", '{"scripts":{"test":"touch SHOULD_NOT_RUN"}}\n')
        self.write("vendor/ignored.js", "function notEligible() {}\n")
        packet = self.query("overview", view="repo_map")
        data = packet["structure"]
        coverage = data["coverage"]
        self.assertEqual(coverage["eligible"], 7)
        self.assertGreaterEqual(coverage["excluded"], 1)
        self.assertEqual(len({s["path"] for s in packet["evidence"]}), 7)
        declared = {(r["kind"], r["symbol"]) for r in data["relationships"]
                    if r["basis"] == "declared"}
        self.assertTrue({("build_target", "player"), ("test", "smoke"),
                         ("script", "test")} <= declared)
        self.assertFalse((self.root / "SHOULD_NOT_RUN").exists())
        self.assertEqual(packet["checks"], [])
        if "grammar_unavailable" in data["gaps"]:
            self.assertEqual(coverage["parsed"], 0)
            self.assertFalse(any(r.get("basis") == "resolved" for r in data["relationships"]))
            return
        self.assertEqual(coverage["parsed"], 5)
        definitions = {r["symbol"] for r in data["relationships"] if r["kind"] == "defines"}
        self.assertTrue({"tune", "play", "tone", "chord"} <= definitions)
        self.assertTrue(any(r["kind"] == "imports" and r.get("target") == "tone.js"
                            for r in data["relationships"]))

    def test_changed_calls_and_incoming_edges(self):
        self.write("caller.cpp", "void refresh() {\n  old_label();\n}\n")
        self.write("old.cpp", "void old_label() {}\n")
        self.write("new.cpp", "void new_label() {}\n")
        original = self.query("refresh", "caller.cpp")["structure"]
        self.write("caller.cpp", "void refresh() {\n  new_label();\n}\n")
        updated = self.query("refresh", "caller.cpp")
        self.assertEqual(updated["structure"],
                         self.query("refresh", "caller.cpp", state="clean")["structure"])
        self.assertNotIn("old_label", json.dumps(updated["structure"]))
        self.write("new_caller.cpp", "void again() { refresh(); }\n")
        self.write("notes.md", "Revisit refresh() here.\n")
        incoming = self.query("refresh", "caller.cpp")
        self.assertTrue({"new_caller.cpp", "notes.md"} <= {s["path"] for s in incoming["evidence"]})
        if "grammar_unavailable" not in original["gaps"]:
            self.assertIn("old_label", json.dumps(original))
            self.assertTrue(any(r["kind"] == "possible_call" and r["status"] == "name_only"
                                and r["target"] == "new.cpp" and r["line"] == 2
                                for r in updated["structure"]["relationships"]))
            self.assertIn("new.cpp", {s["path"] for s in updated["evidence"]})
            self.assertTrue(any(r["basis"] == "textual" and r["path"] == "notes.md"
                                for r in incoming["structure"]["relationships"]))

    def test_ambiguous_dynamic_and_malformed(self):
        self.write("app.js", "ring();\nuser.ring();\n")
        self.write("one.js", "function ring() {}\n")
        self.write("two.js", "function ring() {}\n")
        self.write("bad.js", "function ring( {\n")
        self.write("page.erb", "<%= ring() %>\n")
        packet = self.query("ring", "one.js")
        self.assertTrue({"bad.js", "page.erb"} <= {s["path"] for s in packet["evidence"]})
        data = packet["structure"]
        self.assertIn("text_fallback", data["gaps"])
        self.assertFalse(any(r["basis"] == "resolved" for r in data["relationships"]))
        if "grammar_unavailable" not in data["gaps"]:
            self.assertIn("parse_error", data["gaps"])
            self.assertEqual(data["coverage"]["partially_parsed"], 1)
            calls = [r for r in data["relationships"] if r["kind"] == "possible_call"]
            self.assertEqual({r["status"] for r in calls}, {"ambiguous", "dynamic_unknown"})
            self.assertTrue(all("target" not in r for r in calls))

    def test_opt_in_and_bounded_links(self):
        self.write("entry.rb", "require_relative 'button'\n")
        self.write("button.rb", "def activate\n  1\nend\n")
        for i in range(30):
            self.write(f"note{i}.txt", "entry.rb\n")
        self.assertNotIn("structure", self.query("entry.rb", view="find_code", graph="off"))
        data = self.query("entry.rb", "entry.rb", view="find_code", graph="on")["structure"]
        self.assertLessEqual(len(data["relationships"]), 16)
        self.assertIn("relationship_limit", data["gaps"])
        if "grammar_unavailable" not in data["gaps"]:
            self.assertTrue(any(r.get("target") == "button.rb" for r in data["relationships"]))
        history = self.query("activate", "button.rb", view="symbol_history")
        self.assertEqual(history["evidence"][0]["path"], "button.rb")

    def sql(self, statement, *args, state="state"):
        db = sqlite3.connect(next((self.base / state).glob("*/index.sqlite")))
        try:
            with db:
                return db.execute(statement, args).fetchall()
        finally:
            db.close()

    def test_stored_parses(self):
        self.write("main.js", "import {chord} from './tone.js';\nfunction play() { chord(); }\n")
        self.write("bad.js", "function ring( {\n")
        first = self.query("play", "main.js")
        if "grammar_unavailable" in first["structure"]["gaps"]:
            self.assertEqual(self.sql("SELECT count(*) FROM syntax_outputs"), [(0,)])
            return
        stored = self.sql("SELECT path,key,facts FROM syntax_outputs ORDER BY path")
        self.assertEqual([row[0] for row in stored], ["bad.js", "main.js"])
        self.assertEqual(self.query("play", "main.js"), first)
        self.assertEqual(self.sql("SELECT path,key,facts FROM syntax_outputs ORDER BY path"), stored)

        # The importer is unchanged, but what it imports now exists.
        self.write("tone.js", "export function chord() {}\n")
        linked = self.query("play", "main.js")["structure"]
        self.assertEqual(linked, self.query("play", "main.js", state="clean")["structure"])
        self.assertIn(("imports", "tone.js"), {(r["kind"], r.get("target")) for r in linked["relationships"]})
        (self.root / "tone.js").unlink()
        self.assertEqual(self.query("play", "main.js")["structure"], first["structure"])

        # A row under any other key is parsed again, whatever it holds.
        key, facts = stored[1][1:]
        for other in ("", "x" + key, key[:-1], key.replace("syntax-v3", "syntax-v2")):
            self.sql("UPDATE syntax_outputs SET key=?,facts='1 0' WHERE path='main.js'", other)
            self.assertEqual(self.query("play", "main.js")["structure"], first["structure"])
            self.assertEqual(self.sql("SELECT key,facts FROM syntax_outputs WHERE path='main.js'"), [(key, facts)])

        numbers = facts.split()
        broken = ["", "1", "2 0", "1 1", "1 0 7", "x", "1  0", facts + " 1", facts + " gap", "-1 0"]
        for at, value in ((2, 2), (3, 9), (4, 2), (5, 10**6), (6, 10**6), (2, 2**32)):
            broken.append(" ".join([*numbers[:at], str(value), *numbers[at + 1:]]))
        for damage in broken:
            with self.subTest(damage=damage):
                self.sql("UPDATE syntax_outputs SET facts=? WHERE path='main.js'", damage)
                result = subprocess.run([EXE, "context", "--root", self.root, "--state-dir", self.base / "state",
                                         "--retrieval", "graph", "--task", "play", "--budget-bytes", "8192"],
                                        capture_output=True, timeout=15)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(result.stdout)
                self.assertIn(b"storage_corrupt", result.stderr)

    def test_hostile_source(self):
        self.write("fine.js", "function fine() { return helper(); }\nfunction helper() {}\n")
        hostile = {  # Text, and the gap it has to leave, if any.
            # These took from a minute to forever, or all memory, when only parsing steps were counted.
            "j.rb": ("| '\n    " * 8000, "parse_limit"),
            "k.cpp": ("< < #if\n" * 20000, "parse_limit"),
        }
        base = self.query("fine", "fine.js")["structure"]
        if "grammar_unavailable" in base["gaps"]:
            return
        # A parser stopped halfway cannot free its scanner's few bytes. That is all a leak check may find.
        known = self.base / "leaks"
        known.write_text("leak:external_scanner\nleak:^ts_parser_parse$\n")
        self.env = dict(os.environ, LSAN_OPTIONS=f"suppressions={known}:print_suppressions=0")
        for name, (text, gap) in hostile.items():
            with self.subTest(name=name):
                for other in hostile:
                    (self.root / other).unlink(missing_ok=True)
                self.write(name, text)
                data = self.query("fine", "fine.js", state=name)["structure"]
                self.assertEqual([r for r in data["relationships"] if r["path"] == "fine.js"], base["relationships"])
                self.assertEqual(data["coverage"]["parsed"], 1 + (gap is None))
                self.assertEqual({g for g in data["gaps"] if g.startswith("parse_") or g == "extraction_limit"},
                                 {gap} - {None})
                rows = "SELECT facts FROM syntax_outputs WHERE path=?"
                stored = self.sql(rows, name, state=name)
                self.assertEqual(len(stored), 1)
                self.assertEqual(self.query("fine", "fine.js", state=name)["structure"], data)
                self.assertEqual(self.sql(rows, name, state=name), stored)

    def test_time_limit_is_not_stored(self):
        self.write("fine.js", "function fine() {}\n")
        self.write("slow.js", "class#)\x01asyncasyncexport\n" * 36000)
        data = self.query("fine", "fine.js")["structure"]
        if "grammar_unavailable" in data["gaps"]:
            return
        self.assertIn("parse_timeout", data["gaps"])
        self.assertEqual(data["coverage"]["formats"]["javascript"], {"eligible": 2, "parsed": 1})
        self.assertEqual(self.sql("SELECT path FROM syntax_outputs"), [("fine.js",)])

    def test_graph_and_graph_spans_are_deterministic(self):
        self.write("route.js", "function dispatch() {\n  return sendParcel();\n}\n")
        self.write("send.js", "function sendParcel() { return 1; }\n")
        self.write("readme.txt", "Packaging guide for sendParcel\n")
        packets = {name: [] for name in ("graph", "graph_spans")}
        for run in range(4):
            for retrieval in packets:
                state = self.base / f"{retrieval}-{run}"
                command = [EXE, "context", "--root", self.root, "--state-dir", state,
                           "--retrieval", retrieval, "--memory", "off", "--task", "sendParcel",
                           "--budget-bytes", "8192", "--json"]
                result = subprocess.run(command, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stderr)
                packet = json.loads(result.stdout)
                for span in packet["evidence"]:
                    span.pop("handle", None)
                packets[retrieval].append(packet)
        for retrieval, runs in packets.items():
            for packet in runs[1:]:
                self.assertEqual(packet, runs[0], retrieval)


if __name__ == "__main__":
    unittest.main()
