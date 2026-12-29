#!/usr/bin/env python3
"""Every option of slice and impact on every kind of file, in one server, so that a sanitizer build sees each of them."""
import itertools
import json
import subprocess
import unittest

from support import ProjectTest

# For each language a type, a function that calls another one with a nested function in between, and the line of that call.
LANGUAGES = {
    "py": "import os\n\n\nclass Holder{n}:\n    # Runs it.\n    def method_of_{n}(self):\n        def nested_in_{n}():\n            return 1\n        return target_function_{n}(self)\n\n\ndef target_function_{n}(x):\n    return x\n",
    "js": "import { a } from './a';\n\nclass Holder{n} {\n  // Runs it.\n  method_of_{n}() {\n    const nested_in_{n} = () => 1;\n    return target_function_{n}(this);\n  }\n}\n\nfunction target_function_{n}(x) { return x; }\n",
    "rs": "use std::fmt;\n\nstruct Holder{n};\nimpl Holder{n} {\n    /// Runs it.\n    fn method_of_{n}(&self) -> u8 {\n        fn nested_in_{n}() -> u8 { 1 }\n        target_function_{n}(1)\n    }\n}\n\nfn target_function_{n}(x: u8) -> u8 { x }\n",
    "go": "package a\n\nimport \"fmt\"\n\ntype Holder{n} struct{}\n\n// Runs it.\nfunc (h Holder{n}) method_of_{n}() int {\n\treturn target_function_{n}(1)\n}\n\nfunc target_function_{n}(x int) int { return x }\n",
    "java": "import java.util.List;\n\nclass Holder{n} {\n  // Runs it.\n  int method_of_{n}() {\n    return target_function_{n}(1);\n  }\n  int target_function_{n}(int x) { return x; }\n}\n",
    "c": "#include <stdio.h>\n\nint target_function_{n}(int x) { return x; }\n\n/* Runs it. */\nint method_of_{n}(void) {\n  return target_function_{n}(1);\n}\n",
    "rb": "require 'set'\n\nclass Holder{n}\n  # Runs it.\n  def method_of_{n}\n    target_function_{n}(1)\n  end\n  def target_function_{n}(x)\n    x\n  end\nend\n",
}
for _kind, _word in (("kt", "fun"), ("swift", "func"), ("scala", "def"), ("php", "function")):
    LANGUAGES[_kind] = ("<?php\n" if _kind == "php" else "import a\n") + LANGUAGES["java"].split("\n", 1)[1].replace("  int ", f"  {_word} ")
SAME = {"js": ("jsx", "ts", "tsx", "vue", "svelte"), "java": ("cs",), "c": ("cpp", "h")}
PYTHON = LANGUAGES["py"]
ODD = {
    "empty.py": "", "empty.txt": "", "empty.unknown": "",
    "one.py": "x", "one.txt": "x", "newline.py": "\n", "newline.txt": "\n",
    "blank.py": "\n \n\t\n\n", "blank.txt": "\n \n\t\n\n",
    "comments.py": "# one\n\n# two\n", "comments.rs": "// one\n/* two\n",
    "notes.txt": "import x\n\nmethod_of_py()\ntarget_function_py()\n", "notes.md": "# Title\n\n`target_function_py` must hold.\n",
    "data.json": '{"scripts": {"a": "b"}}\n', "settings.toml": "[a]\nb = 1\n", "run.sh": "import x\nrun() {\n  target_function_py\n}\n", "Makefile": "all:\n\techo\n",
    "crlf.py": PYTHON.replace("{n}", "crlf").replace("\n", "\r\n"), "mark.py": "\ufeff" + PYTHON.replace("{n}", "mark"),
    "no_end.py": PYTHON.replace("{n}", "no_end").rstrip("\n"), "no_end.txt": "one\ntwo",
    "accents.py": "def größe():\n    return '\U0001f600'\n\ndef b():\n    return größe()\n",
    "long.py": "def long_line():\n    return '" + "é" * 6000 + "'\n", "long.txt": "é" * 6000 + "\n",
    "broken.py": "class A(:\n  def broken_one(\n)]}\n\ndef broken_two():\n    broken_one(\n", "broken.js": "function broken_three( { ] `${ '\nbroken_three(",
    "brackets.rs": "}}})]\nfn after() {}\n((({{{\n",
}
PLACES = ("none", "first", "middle", "last", "beyond")
REFUSALS = {"budget_too_small", "no_definition", "invalid_arguments", "symbol_not_found"}


class Options(ProjectTest):
    def setUp(self):
        super().setUp()
        self.files, self.calls = {}, []
        for language, text in LANGUAGES.items():
            for kind in (language, *SAME.get(language, ())):
                source = text.replace("{n}", kind)
                if kind in ("vue", "svelte"):
                    source = f"<script>\n{source}</script>\n<p>text</p>\n"
                self.files[f"src/{kind}.{kind}"] = source
                lines = source.split("\n")
                called = next(i for i, line in enumerate(lines, 1) if f"target_function_{kind}(" in line and ("return" in line or "    target" in line) and "x)" not in line)
                target = next(i for i, line in enumerate(lines, 1) if f"target_function_{kind}(" in line and i != called)
                self.calls.append((f"src/{kind}.{kind}", called, f"target_function_{kind}", f"src/{kind}.{kind}", target))
        self.files.update(ODD)
        for path, text in self.files.items():
            self.write(path, text)
        # From a file without a known language, and to one.
        self.calls.append(("notes.txt", 4, "target_function_py", "src/py.py", 12))
        self.calls.append(("accents.py", 5, "größe", "notes.txt", 1))

    def ask(self, asked):
        """Sends one request after another, because the queue is short, and gives each answer or the name of the error."""
        with subprocess.Popen(self.command("mcp"), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as server:
            def send(**message):
                server.stdin.write(json.dumps({"jsonrpc": "2.0", **message}) + "\n")
                server.stdin.flush()
            send(id=0, method="initialize", params={"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
            server.stdout.readline()
            send(method="notifications/initialized")
            for name, arguments in asked:
                try:
                    send(id=1, method="tools/call", params={"name": name, "arguments": arguments})
                    line = server.stdout.readline()
                except BrokenPipeError:
                    line = ""
                if not line:
                    self.fail(f"{name} {arguments} ended the server:\n{server.communicate()[1][-4000:]}")
                reply = json.loads(line)
                if "error" in reply:
                    yield name, arguments, reply["error"]["data"]["error"], None
                else:
                    text = reply["result"]["content"][0]["text"]
                    self.assertLessEqual(len(text.encode()), arguments["budget"]["bytes"])
                    yield name, arguments, None, json.loads(text)
            server.stdin.close()
            self.assertEqual((server.wait(60), server.stderr.read()), (0, ""))

    def slices(self):
        parts = [list(some) for size in range(4) for some in itertools.combinations(("header", "callers", "callees"), size)]
        for path, text in self.files.items():
            count = len(text.encode().split(b"\n")) - text.endswith("\n") if text else 0
            at = {"none": 0, "first": 1, "middle": count // 2 + 1, "last": max(count, 1), "beyond": count + 1}
            for place, end, include, outer in itertools.product(PLACES, PLACES, parts, (None, 0, 1, 16)):
                # Every pair of options, and not every combination of all four.
                if sum((place not in ("none", "middle"), end != "none", len(include) not in (0, 3), outer not in (None, 1))) > 1:
                    continue
                # Without a line, the others are only refused.
                if place == "none" and (end != "none" or include or outer is not None) and path != "notes.txt":
                    continue
                options = {"path": path, "line": at[place], "end_line": at[end], "include": include, "outer": outer}
                yield {key: value for key, value in options.items() if value or value == 0 and key == "outer"}
        for symbol, path in self.symbols():
            for include, outer in itertools.product(parts, (None, 1)):
                options = {"symbol": symbol, "path": path, "include": include, "outer": outer}
                yield {key: value for key, value in options.items() if value}

    def symbols(self):
        for path in self.files:
            kind = path.rsplit(".", 1)[-1]
            names = [f"Holder{kind}", f"method_of_{kind}", f"nested_in_{kind}", f"target_function_{kind}"] if path.startswith("src/") else ["method_of_py"]
            yield from ((name, path) for name in names)
        for name in ("Holderpy", "Holderpy.method_of_py", "method_of_rs", "target_function_js", "größe", "long_line", "broken_one", "broken_three", "A", "after", "::", "none"):
            yield name, None

    def impacts(self):
        for symbol, path in [*self.symbols(), ("/users/:id", None), ("/", None)]:
            for hops, include in itertools.product((None, 1, 6), (None, ["tests"], ["importers"], ["tests", "importers"])):
                options = {"symbol": symbol, "path": path, "hops": hops, "include": include}
                yield {key: value for key, value in options.items() if value}

    def test_every_option_on_every_file(self):
        """Fails when there is a new option, so that it gets its place here."""
        tools = {name: set(tool["inputSchema"]["properties"]) - {"budget", "budget_tokens"} for name, tool in self.tools().items()}
        self.assertEqual(tools["read_symbol"], {"symbol", "path", "line", "end_line", "outer", "include", "plain_text"})
        self.assertEqual(tools["impact"], {"symbol", "path", "hops", "include", "plain_text"})
        content = {path: text.encode().split(b"\n") for path, text in self.files.items()}
        for bound in (False, True):
            if bound:
                self.bind(*self.calls)
            reasons, answered = set(), 0
            budgets = (16384,) if bound else (16384, 700)
            asked = [(name, {**options, "budget": {"bytes": budget}}) for budget in budgets
                     for name, all_options in (("read_symbol", self.slices()), ("impact", self.impacts())) for options in all_options]
            for name, options, error, packet in self.ask(asked):
                if error:
                    self.assertIn(error, REFUSALS, (name, options))
                    continue
                answered += 1
                for key in ("callers", "callees"):
                    reasons |= {(row["reason"], row["certainty"], row["path"]) for row in packet.get(key, []) if "path" in row}
                if "text" in packet:
                    lines = b"\n".join(content[packet["path"]][packet["start"] - 1:packet["end"]])
                    self.assertEqual(packet["text"].encode(), lines.removesuffix(b"\r"), options)
                    for line, text in packet.get("header", []):
                        self.assertEqual(text.encode(), content[packet["path"]][line - 1].removesuffix(b"\r"), options)
                        self.assertLess(line, packet["start"])
            self.assertGreater(answered, len(asked) // 3)
            certain = {path for reason, certainty, path in reasons if certainty == "certain"}
            self.assertEqual(certain, {path for path, *_ in self.calls if path.startswith("src/")} if bound else set())
            self.assertEqual({reason for reason, certainty, _ in reasons if certainty == "certain"}, {"approved_import"} if bound else set())


if __name__ == "__main__":
    unittest.main()
