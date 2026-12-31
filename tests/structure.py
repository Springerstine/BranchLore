"""BRANCHLORE_SHARED_EXES, a path list, names other builds that take turns with this one on one database."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest


EXE = Path(sys.argv.pop(1)).resolve()
SHARED = [Path(p) for p in os.environ.get("BRANCHLORE_SHARED_EXES", "").split(os.pathsep) if p]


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

    def query(self, task, *anchors, view="impact_slice", state="state", graph=None, to=None, exe=EXE):
        command = [exe, "context", "--root", self.root, "--state-dir", self.base / state,
                   "--view", view, "--task", task, "--budget-bytes", "16384", "--json"]
        for path in anchors:
            command.extend(["--anchor", path])
        if graph:
            command.extend(["--graph", graph])
        if to:
            command.extend(["--to", to])
        result = subprocess.run(command, capture_output=True, timeout=60 if self.env else 45, env=self.env)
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
                                        capture_output=True, timeout=45)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(result.stdout)
                self.assertIn(b"storage_corrupt", result.stderr)

    def facts(self, task, *anchors, **options):
        """Relationships as tuples, or None in a build without grammars."""
        data = self.query(task, *anchors, **options)["structure"]
        if "grammar_unavailable" in data["gaps"]:
            self.assertEqual(data["coverage"]["parsed"], 0)
            return None
        return {(r["kind"], r["path"], r["line"], r.get("symbol"), r.get("status"), r.get("target"),
                 r.get("target_line")) for r in data["relationships"]}

    def test_python_definitions_and_calls(self):
        self.write("shop.py", "LIMIT = 3\n\n\nclass Shop:\n    size = 1\n\n    def price(self, item):\n"
                   "        return convert(item)\n\n\n@cached\nasync def convert(item):\n    local = item.price()\n"
                   "    return (lambda: missing(local))\n")
        found = self.facts("price convert Shop LIMIT size local missing", "shop.py")
        if found is None:
            return
        self.assertEqual({f for f in found if f[0] != "mentions"}, {
            ("defines", "shop.py", 1, "LIMIT", None, None, None),
            ("defines", "shop.py", 4, "Shop", None, None, None),
            ("defines", "shop.py", 7, "price", None, None, None),
            ("possible_call", "shop.py", 8, "convert", "name_only", "shop.py", 12),
            ("defines", "shop.py", 12, "convert", None, None, None),
            ("possible_call", "shop.py", 13, "price", "dynamic_unknown", None, None),
            ("possible_call", "shop.py", 14, "missing", "unresolved", None, None)})
        path = self.query("price", view="path", to="convert")["structure"]
        self.assertEqual((path["result"], [r["caller"] for r in path["relationships"]]), ("candidate", ["price"]))

    def test_python_overloads_are_declarations(self):
        self.write("typed.py", "import typing\nfrom typing import overload\n\n@overload\ndef pick(a: int) -> int: ...\n"
                   "@typing.overload\ndef pick(a: str) -> str: ...\ndef pick(a):\n    return a\n\n"
                   "def use():\n    return pick(1)\n")
        found = self.facts("pick", "typed.py")
        if found is None:
            return
        self.assertEqual({f[:3] for f in found if f[3] == "pick" and f[0] in ("defines", "declares")},
                         {("declares", "typed.py", 5), ("declares", "typed.py", 7), ("defines", "typed.py", 8)})
        self.assertIn(("possible_call", "typed.py", 12, "pick", "name_only", "typed.py", 8), found)

    def test_python_imports(self):
        self.write("lib/pkg/__init__.py", "from .core import run\n")
        self.write("lib/pkg/core.py", "from . import util\nfrom ..outside import x\nimport os, pkg.util as u\n"
                   "from pkg import util, run\nfrom pkg.missing import y\nfrom ... import z\nfrom .core import run\n")
        self.write("lib/pkg/util.py", "from __future__ import annotations\n")
        self.write("lib/outside.py", "x = 1\n")
        def imports(path):
            found = self.facts(path, path)
            return found and {(f[2], f[4], f[5]) for f in found if f[0] == "imports" and f[1] == path}
        if self.facts("run", "lib/pkg/core.py") is None:
            return
        package, util = "lib/pkg/__init__.py", "lib/pkg/util.py"
        self.assertEqual(imports(package), {(1, "module_candidate", "lib/pkg/core.py")})
        self.assertEqual(imports("lib/pkg/core.py"), {
            (1, "module_candidate", package), (1, "module_candidate", util),
            (2, "module_candidate", "lib/outside.py"),
            (3, "unresolved", None), (3, "module_candidate", util),
            (4, "module_candidate", package), (4, "module_candidate", util),
            (5, "unresolved", None), (6, "unresolved", None)})
        self.assertEqual(imports(util), set())

    def test_languages_do_not_answer_for_each_other(self):
        self.write("run.py", "def start():\n    run()\n\ndef run():\n    pass\n")
        self.write("run.cpp", "void run() {}\nvoid begin() { run(); }\n")
        self.write("only.js", "function chime() {}\n")
        self.write("chime.py", "chime()\n")
        found = self.facts("run chime", "run.py", "run.cpp")
        if found is None:
            return
        calls = {f[1:] for f in found if f[0] == "possible_call"}
        self.assertEqual(calls, {("run.py", 2, "run", "name_only", "run.py", 4),
                                 ("run.cpp", 2, "run", "name_only", "run.cpp", 1),
                                 ("chime.py", 1, "chime", "unresolved", None, None)})
        for start in ("start", "begin"):
            self.assertEqual(self.query(start, view="path", to="run")["structure"]["result"], "candidate")
        self.assertEqual(self.query("start", view="path", to="chime")["structure"]["result"], "unknown")
        # Without another name there is nothing to tell them apart by.
        self.assertEqual(self.query("run", view="explain")["structure"]["result"], "ambiguous")

    def test_hostile_source(self):
        self.write("fine.js", "function fine() { return helper(); }\nfunction helper() {}\n")
        names = [c * 250 for c in "ABCD"] + ["EEE"]
        hostile = {  # Text, and the gap it has to leave, if any.
            "a.py": ("x = " + "(\n" * 60000 + ")\n" * 60000, None),
            "b.py": ("".join(" " * i + f"def f{i}():\n" for i in range(900)) + " " * 900 + "pass\n", "parse_error"),
            "c.py": ("from a import (\n" + ",\n".join(f"n{i}" for i in range(20000)) + ")\n", None),
            "d.py": ("def broken(:\n", "parse_error"),
            "e.py": ("def ( [ {\n" * 3000, "parse_error"),
            "z.py": ("x = 1\n" * 170000, "extraction_limit"),
            # These took from a minute to forever, or all memory, when only parsing steps were counted.
            "g.py": ("\x01\x02 def ( [ {\n" * 20000, "parse_error"),
            "h.py": ("yield ; not not\n\t" * 20000, "parse_limit"),
            "i.py": ("\\\n" * 100000, "parse_limit"),
            "j.rb": ("| '\n    " * 8000, "parse_limit"),
            # This C++ text still exceeds the parser heap on this Mac. The older
            # "< < #if" text finishes here as a syntax error and never hits the limit.
            "k.cpp": ("?:\n" * 20000, "parse_limit"),
            # The state of these does not fit the scanners' buffer. The first and the last overflowed it by a byte.
            "l.py": ("".join(" " * i + "if x:\n" for i in range(600)) + " " * 600 + 'f"{a}"\n', "parse_error"),
            "m.rb": (f"x = <<{'A' * 300}\nhi\n{'A' * 300}\n", None),
            "n.rb": (f"f({', '.join('<<' + name for name in names)})\n" + "".join(f"hi\n{name}\n" for name in names), None),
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
        # This JavaScript text still needs more than five seconds of parser CPU
        # on this Mac. The older "class#)" text stops here at the first error.
        self.write("slow.js", ("a/**/b/**/" * 409 + "\n") * 200)
        data = self.query("fine", "fine.js")["structure"]
        if "grammar_unavailable" in data["gaps"]:
            return
        self.assertIn("parse_timeout", data["gaps"])
        self.assertEqual(data["coverage"]["formats"]["javascript"], {"eligible": 2, "parsed": 1})
        self.assertEqual(self.sql("SELECT path FROM syntax_outputs"), [("fine.js",)])

    @unittest.skipUnless(SHARED, "BRANCHLORE_SHARED_EXES is not set")
    def test_builds_share_a_database(self):
        self.write("play.py", "from tone import chord\n\ndef play():\n    chord()\n")
        self.write("tone.py", "def chord():\n    return 4\n")
        self.write("play.js", "import {chime} from './chime.js';\nfunction playing() { chime(); }\n")
        self.write("chime.js", "export function chime() { return 4; }\n")
        def answer(exe, state):
            packet = self.query("play chord chime", "play.py", "play.js", state=state, exe=exe)
            for span in packet["evidence"]:
                span.pop("handle")
            return packet
        def check(label):
            # First the others, so this build starts from a database made by each of them.
            for turn, exe in enumerate([*SHARED, EXE, *reversed(SHARED), EXE, EXE]):
                with self.subTest(label=label, turn=turn, exe=exe):
                    self.assertEqual(answer(exe, "shared"), answer(exe, f"alone-{label}-{turn}"))
        check("first")
        self.write("tone.py", "\n\ndef chord():\n    return 5\n")
        check("edited")
        for i, exe in enumerate(SHARED):
            with self.subTest(upgraded=exe):
                answer(exe, f"upgraded-{i}")
                self.assertEqual(answer(EXE, f"upgraded-{i}"), answer(EXE, "shared"))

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
                result = subprocess.run(command, capture_output=True, timeout=45)
                self.assertEqual(result.returncode, 0, result.stderr)
                packet = json.loads(result.stdout)
                for span in packet["evidence"]:
                    span.pop("handle", None)
                packets[retrieval].append(packet)
        for packet in packets["graph"]:
            self.assertEqual(packet["evidence"], [])
            self.assertEqual(packet["omitted"]["spans"], 0)
        for packet in packets["graph"] + packets["graph_spans"]:
            if "grammar_unavailable" not in packet["structure"]["gaps"]:
                self.assertIn("send.js", {item["path"] for item in packet["structure"]["relationships"]})
        for packet in packets["graph_spans"]:
            if "grammar_unavailable" not in packet["structure"]["gaps"]:
                self.assertIn(("send.js", 1), {(span["path"], span["start"]) for span in packet["evidence"]})
        for retrieval, runs in packets.items():
            for packet in runs[1:]:
                self.assertEqual(packet, runs[0], retrieval)


if __name__ == "__main__":
    unittest.main()
