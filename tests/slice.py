#!/usr/bin/env python3
"""slice and read_symbol return exact text, only from indexed files, within the budget."""
import json
import os
import random
import shutil
import subprocess
import sys
import threading
import time
import unicodedata
import unittest
import unittest.mock

from support import ProjectTest

RUST = """\
use std::fmt;

/// Counts things.
#[derive(Debug)]
pub struct Counter { value: u32 }

impl Counter {
    /// Adds one.
    #[inline]
    pub fn bump(&mut self) -> u32 {
        // } not the end
        let text = "}";
        self.value += 1;
        self.value
    }
}

trait Shape {
    fn area(&self) -> f64;
}

fn main() {
    let mut c = Counter { value: 0 };
    c.bump();
}
"""

TS = """\
import { invoke } from "./api";

export interface User { id: string }

export class Store {
  async load(id: string): Promise<{ user: User }> {
    return { user: await fetchUser(id) };
  }
}

export const fetchUser = async (id: string): Promise<User> => {
  return invoke("get_user", { id });
};
"""

SAMPLES = {
    "a.py": ("class A:\n    @cached\n    def run(self):\n        return 1\n\n    x = 2\n", "run", 2, 4),
    "a.go": ("package a\n\nfunc (s *Server) Serve(n int) error {\n\treturn nil\n}\n", "Serve", 3, 5),
    "a.java": ("class A {\n  @Override\n  public int size() {\n    return 1;\n  }\n}\n", "size", 2, 5),
    "a.kt": ("class A {\n  fun size(): Int {\n    return 1\n  }\n}\n", "size", 2, 4),
    "a.cs": ("namespace N {\n class A {\n  public int Size() {\n    return 1;\n  }\n }\n}\n", "Size", 3, 5),
    "a.swift": ("class A {\n  func size() -> Int {\n    return 1\n  }\n}\n", "size", 2, 4),
    "a.scala": ("object A {\n  def size(): Int = {\n    1\n  }\n}\n", "size", 2, 4),
    "a.php": ("<?php\nclass A {\n  public function size() {\n    return 1;\n  }\n}\n", "size", 3, 5),
    "a.rb": ("class A\n  def size\n    1\n  end\nend\n", "size", 2, 4),
    "a.c": ("struct p { int x; };\n\nstatic int size(struct p *q)\n{\n  return q->x;\n}\n", "size", 3, 6),
    "a.cpp": ("namespace n {\ntemplate <class T>\nT size(T x) {\n  return x;\n}\n}\n", "size", 2, 5),
    "a.js": ("export function size(a) {\n  return `${a} }`;\n}\n", "size", 1, 3),
}


class SliceTest(ProjectTest):
    def slice(self, *args, **options):
        return self.cli("slice", *args, **options)

    def lines(self, path, first, last):
        return b"\n".join((self.root / path).read_bytes().split(b"\n")[first - 1:last]).decode()

    def test_a_symbol_is_read_in_full(self):
        self.write("src/lib.rs", RUST)
        self.write("web/store.ts", TS)
        for symbol, path, first, last, kind in [
                ("Counter", "src/lib.rs", 4, 5, "struct"), ("bump", "src/lib.rs", 9, 15, "function"),
                ("Counter::bump", "src/lib.rs", 9, 15, "function"), ("Shape", "src/lib.rs", 18, 20, "trait"),
                ("Store", "web/store.ts", 5, 9, "class"), ("Store.load", "web/store.ts", 6, 8, "function"),
                ("fetchUser", "web/store.ts", 11, 13, "function"), ("User", "web/store.ts", 3, 3, "interface")]:
            with self.subTest(symbol=symbol):
                answer = self.slice("--symbol", symbol)
                self.assertEqual((answer["path"], answer["start"], answer["end"], answer["kind"]),
                                 (path, first, last, kind))
                self.assertEqual(answer["text"], self.lines(path, first, last))
                self.assertTrue(answer["complete"])
                self.assertEqual(self.call("read_symbol", symbol=symbol, path=path), self.slice(
                    "--symbol", symbol, "--path", path))

    def test_languages(self):
        for path, (text, symbol, first, last) in SAMPLES.items():
            self.write(path, text)
            answer = self.slice("--path", path, "--symbol", symbol)
            self.assertEqual((answer["start"], answer["end"], answer["kind"]), (first, last, "function"), path)
            self.assertEqual(answer["text"], self.lines(path, first, last))

    def test_line_range_and_enclosing_definition(self):
        self.write("src/lib.rs", RUST)
        at = ["--path", "src/lib.rs", "--line", 13]
        self.assertEqual(self.slice(*at)["symbol"], "bump")
        outer = self.slice(*at, "--outer", 1)
        self.assertEqual((outer["kind"], outer["start"], outer["end"]), ("impl", 7, 16))
        self.assertEqual(self.slice(*at, "--outer", 9)["start"], 7)
        exact = self.slice(*at, "--end-line", 14)
        self.assertEqual((exact["text"], exact["kind"]), (self.lines("src/lib.rs", 13, 14), "lines"))
        whole = self.slice("--path", "src/lib.rs", "--line", 1, "--end-line", 4194304)
        self.assertEqual(whole["text"] + "\n", RUST)
        self.assertEqual(self.slice("--path", "src/lib.rs", "--line", 99, error="invalid_arguments")["lines"], 25)
        self.slice("--path", "src/lib.rs", "--line", 2, error="no_definition")

    def test_exact_bytes(self):
        text = "x\r\n\tdef  é \U0001f600 \"q\" \\ \r\n\n  z  \r\n"
        self.write("notes.txt", text)
        answer = self.slice("--path", "notes.txt", "--line", 1, "--end-line", 4)
        self.assertEqual(answer["text"] + "\r\n", text)
        long = "y" * 5000
        self.write("long.txt", long)
        self.assertEqual(self.slice("--path", "long.txt", "--line", 1, "--end-line", 1, "--budget-bytes", 9000)["text"], long)

    def test_names_that_several_have_are_listed(self):
        self.write("a.py", "def run():\n    return 1\n")
        self.write("b.py", "class B:\n    def run(self):\n        return 2\n")
        answer = self.slice("--symbol", "run")
        self.assertTrue(answer["ambiguous"])
        self.assertNotIn("text", answer)
        self.assertEqual([(d["path"], d["line"]) for d in answer["definitions"]], [("a.py", 1), ("b.py", 2)])
        self.assertEqual(self.slice("--symbol", "B.run")["path"], "b.py")
        self.assertEqual(self.slice("--symbol", "run", "--path", "a.py")["path"], "a.py")
        fuzzy = self.slice("--symbol", "C.run")
        self.assertEqual(fuzzy["match"], "fuzzy")
        self.assertEqual([d["symbol"] for d in fuzzy["definitions"]], ["run", "run"])
        self.assertNotIn("text", fuzzy)
        self.slice("--symbol", "...", error="symbol_not_found")

    def test_a_path_alone_lists_definitions(self):
        self.write("src/lib.rs", RUST)
        answer = self.slice("--path", "src/lib.rs")
        self.assertEqual([d["name"] for d in answer["symbols"]],
                         ["Counter", "Counter", "bump", "Shape", "area", "main"])
        self.assertEqual([(d["kind"], d["start_line"], d["end_line"]) for d in answer["symbols"]][2],
                         ("function", 9, 15))
        self.assertNotIn("text", answer)
        self.assertNotIn("definitions", answer)

    def test_context(self):
        self.write("src/lib.rs", RUST)
        parts = ["--include", "header", "--include", "callers", "--include", "callees"]
        answer = self.slice("--symbol", "bump", *parts)
        self.assertEqual(answer["header"], [[1, "use std::fmt;"], [7, "impl Counter {"], [8, "    /// Adds one."]])
        caller, = answer["callers"]
        self.assertEqual((caller["symbol"], caller["call_line"], caller["certainty"]), ("main", 24, "inferred"))
        self.assertEqual(answer["callees"], [])
        self.assertEqual(self.slice("--symbol", "main", *parts)["callees"][0]["symbol"], "bump")
        # The text comes first. What does not fit is counted.
        small = self.slice("--symbol", "bump", *parts, "--budget-bytes", len(json.dumps(answer)) - 200)
        self.assertTrue(small["complete"])
        self.assertEqual((small["callers"], small["callers_omitted"]), ([], 1))

    def test_every_budget(self):
        body = "".join(f"    v{i} = 'é{i}\\n\"'\n" + "\n" * (i % 3) for i in range(12))
        self.write("a.py", f"# Notes\ndef run():\n{body}\ndef go():\n    run()\n")
        lines = (self.root / "a.py").read_text().split("\n")
        ask = ["--symbol", "run", "--include", "callers", "--include", "header"]
        size = len(self.run_cli("slice", *ask).stdout) - 1     # "limit" has one digit less.
        seen = 0
        for budget in range(300, size + 3):
            result = self.run_cli("slice", *ask, "--budget-bytes", budget)
            if result.returncode:
                self.assertEqual((json.loads(result.stderr)["error"], seen), ("budget_too_small", 0))
                continue
            self.assertLessEqual(len(result.stdout), budget)
            answer = json.loads(result.stdout)
            last = answer["end"]
            self.assertEqual(answer["text"], "\n".join(lines[1:last]))
            self.assertGreaterEqual(last, seen, "a larger budget never returns less")
            seen = last
            if not answer["complete"]:
                self.assertEqual(answer["next"], {"line": last + 1, "end_line": last + answer["omitted_lines"]})
            if budget == size:
                self.assertEqual(result.stdout, self.run_cli("slice", *ask).stdout.replace(b"4096", b"%d" % budget))
        self.assertTrue(answer["complete"])
        self.assertNotIn("callers_omitted", answer)

    def test_a_long_text_can_be_read_in_steps(self):
        text = "def run():\n" + "".join(f"    x{i} = {i}\n" for i in range(400)) + "\ndef other():\n    pass\n"
        self.write("a.py", text)
        answer = self.slice("--symbol", "run", "--budget-bytes", 1500)
        parts = [answer["text"]]
        while not answer["complete"]:
            answer = self.slice("--path", "a.py", "--line", answer["next"]["line"], "--end-line",
                                answer["next"]["end_line"], "--budget-bytes", 1500)
            parts.append(answer["text"])
        self.assertEqual("\n".join(parts), text.split("\n\ndef other")[0])

    def test_what_is_not_indexed_is_refused_in_one_way(self):
        # Put together here, so that this file is not taken for one with a secret.
        secret, name = "q7Lr" + "9TzK2mWx" * 4, "api" + "_key"
        self.write(".gitignore", "ignored.py\n")
        self.write("ok.py", "def fine():\n    return 1\n")
        self.write("ignored.py", "def hidden_one():\n    return 1\n")
        self.write("config.py", f"def hidden_two():\n    {name} = '{secret}'\n")
        self.write(".env", "def hidden_three():\n")
        self.write("data.bin", b"\0\1def hidden_four():\n")
        outside = self.base / "outside.py"
        outside.write_text("def hidden_five():\n    return 1\n")
        (self.root / "link.py").symlink_to(outside)
        (self.root / "linked").symlink_to(self.base)
        paths = ["ignored.py", "config.py", ".env", "data.bin", "link.py", "linked/outside.py", "missing.py",
                 "../outside.py", str(outside), "./ok.py", "src/../ok.py", ".git/config", "ok.py/", "ok.py\n"]
        failures = set()
        for path in paths:
            for more in ([], ["--line", "1"], ["--symbol", "fine"], ["--line", "1", "--end-line", "2"]):
                result = self.run_cli("slice", "--path", path, *more)
                self.assertEqual((result.returncode, result.stdout), (1, b""), path)
                failures.add(result.stderr)
        self.assertEqual({json.loads(failure)["error"] for failure in failures}, {"blocked_path"})
        self.assertEqual(len(failures), 1, "the reason must not differ")
        replies = self.session([("tools/call", {"name": "read_symbol", "arguments": {"path": path, "line": 1}})
                                for path in paths])
        errors = {json.dumps(reply["error"]) for reply in replies}
        self.assertEqual(len(errors), 1)
        for word in ("secret", "ignored", "symlink", "status", "--excluded"):
            self.assertNotIn(word, errors.copy().pop())
        for name in ("hidden_one", "hidden_two", "hidden_three", "hidden_four", "hidden_five"):
            self.slice("--symbol", name, error="symbol_not_found")

    def test_what_git_ignores_here_is_refused(self):
        """On macOS, Git ignores upper and lower case in names, and compares accents in their composed form."""
        composed, apart = (unicodedata.normalize(form, "caf\u00e9") for form in ("NFC", "NFD"))
        cases = [("*.LOCAL.py", "x.local.py"), ("Notes/", "notes/a.py"), (f"{composed}.py", f"{apart}.py"),
                 (f"{composed}/", f"{apart}/a.py"), ("a.py", "a.py"), ("b.py", "a.py"), ("*.py\n!Keep.py", "Keep.py")]
        for where in (".gitignore", ".git/info/exclude"):
            for number, (rules, name) in enumerate(cases):
                with self.subTest(where=where, rules=ascii(rules), name=ascii(name)):
                    self.root = self.base / f"{number}{len(where)}"
                    self.root.mkdir()
                    subprocess.run(["git", "init", "-q", self.root], check=True)
                    self.write(where, rules + "\n")
                    self.write(name, "def run():\n    return 1\n")
                    ignored = subprocess.run(["git", "-C", self.root, "check-ignore", "-q", name]).returncode == 0
                    if ignored:
                        self.slice("--path", name, error="blocked_path")
                        self.slice("--symbol", "run", error="symbol_not_found")
                    else:
                        self.assertEqual(self.slice("--symbol", "run")["path"], name)

    def macos_ignores_case(self):
        """Whether repomem ignores case here whatever the config says: on macOS or Windows, unless the volume is case-sensitive."""
        (self.base / "probe").touch()
        return sys.platform in ("darwin", "win32") and (self.base / "PROBE").exists()

    def test_a_repository_that_ignores_case(self):
        """With core.ignorecase, Git ignores case in ignore rules on every system. Git itself is asked what it ignores."""
        off = ["", "[core]\n\tignorecase = false\n", "[core]\n\tignorecase = true\n\tignorecase = no\n",
               "[core]\n\t# ignorecase = true\n", '[core "x"]\n\tignorecase = true\n', "[other]\n\tignorecase = true\n",
               "[core]\n\tignorecase =\n", '[core]\n\tpager = "a\\n[core] ignorecase = true"\n', "[core]\n\tignorecase = 0 ; true\n"]
        on = ["[core]\n\tignorecase = true\n", "[CORE] IgnoreCase=Yes\n", "[core]\n\tignorecase\n", '[core]\nignorecase = "on" # x\n',
              "[core]\r\n\tignorecase = true\r\n", "[core]\n\tignorecase = false\n[a]\n\tb = c\n[core]\n\tignorecase = 1\n",
              "[core]\n\tignorecase = tr\\\nue\n", "\ufeff[core]\n\tignorecase = true"]
        always = self.macos_ignores_case()
        for number, text in enumerate(off + on):
            with self.subTest(text):
                self.root = self.base / f"case{number}"
                self.root.mkdir()
                subprocess.run(["git", "init", "-q", self.root], check=True)
                self.write(".gitignore", "*.LOCAL.py\nNotes/\n!Keep.LOCAL.py\n")
                for name in ("x.local.py", "notes/a.py", "open.py", "Keep.LOCAL.py"):
                    self.write(name, "def run():\n    return 1\n")
                (self.root / ".git/config").write_bytes(("[core]\n\trepositoryformatversion = 0\n" if number % 2 else "").encode() + text.encode()
                                                        if not text.startswith("\ufeff") else text.encode())
                for name in ("x.local.py", "notes/a.py", "open.py"):
                    check = subprocess.run(["git", "-C", self.root, "check-ignore", "-q", name])
                    self.assertIn(check.returncode, (0, 1))
                    self.assertEqual(check.returncode == 0, number >= len(off) and name != "open.py")
                    # On a macOS disk that ignores case, repomem does too, whatever the setting.
                    if check.returncode == 0 or (always and name != "open.py"):
                        self.slice("--path", name, error="blocked_path")
                    else:
                        self.assertEqual(self.slice("--path", name)["path"], name)

    def test_a_config_that_cannot_be_read_excludes_more(self):
        if self.macos_ignores_case():
            self.skipTest("repomem ignores case here anyway")
        self.write(".gitignore", "*.LOCAL.py\n")
        self.write("x.local.py", "def run():\n    return 1\n")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        config = self.root / ".git/config"
        self.assertEqual(self.slice("--path", "x.local.py")["path"], "x.local.py")
        outside = self.base / "config"
        outside.write_text("[core]\n\tignorecase = false\n")
        config.unlink()
        makers = [lambda: config.symlink_to(outside)]
        if hasattr(os, "mkfifo"):
            makers.append(lambda: os.mkfifo(config))
        makers += [lambda: config.write_text("[core\n"),
                   lambda: config.write_text("[core]\n" + "\tx = y\n" * 200000),
                   lambda: config.write_text("[include]\n\tpath = more\n"),
                   lambda: config.write_text('[IncludeIf "gitdir:/"]\n\tpath = more\n')]
        for make in makers:
            make()
            self.slice("--path", "x.local.py", error="blocked_path")
            config.unlink()
        config.write_text("[extensions]\n\tworktreeConfig = true\n")
        (self.root / ".git/config.worktree").write_text("[core]\n\tignorecase = true\n")
        self.slice("--path", "x.local.py", error="blocked_path")

    # No two differ only in case, so that every file system can hold them.
    TREE = [f"{folder}{name}" for folder in ("", "src/", "src/deep/", "Lib/", "Lib/src/", "a b/")
            for name in ("a.py", "B.py", "note.md", "x.local.py", "q!.py", "[z].py")]

    def compare_with_git(self, rules, config=""):
        """Whatever Git ignores must be left out. More may be: .gitignore cannot include again what info/exclude excludes."""
        shutil.rmtree(self.root)
        self.root.mkdir()
        subprocess.run(["git", "init", "-q", self.root], check=True)
        with open(self.root / ".git/config", "a", encoding="utf-8") as file:
            file.write(config)
        for name in self.TREE:
            self.write(name, "x = 1\n")
        for name, text in rules.items():
            (self.root / name).write_bytes(text.encode())
        git = subprocess.run(["git", "-C", self.root, "check-ignore", "-z", "--stdin"], input="\0".join(self.TREE).encode(), capture_output=True)
        self.assertIn(git.returncode, (0, 1), git.stderr)
        ignored = set(git.stdout.decode().split("\0")) - {""}
        out = {entry["path"] for entry in self.cli("status", "--excluded")["excluded_entries"]}
        left_out = {name for name in self.TREE if any(name == path or name.startswith(path + "/") for path in out)}
        self.assertEqual(ignored - left_out, set(), (rules, config))
        return ignored, left_out

    def test_ignore_files_have_the_order_of_git(self):
        exclude = ".git/info/exclude"
        cases = [({".gitignore": "a.py\n", exclude: "!*.py\n"}, "a.py"), ({".gitignore": "a.py\n", exclude: "!a.py\n"}, "a.py"),
                 ({"src/.gitignore": "a.py\n", exclude: "!*.py\n"}, "src/a.py"), ({"src/.gitignore": "deep/\n", exclude: "!*\n"}, "src/deep/a.py"),
                 ({"src/.gitignore": "/a.py\n", ".gitignore": "!*.py\n", exclude: "*.py\n!src/**\n"}, "src/a.py"),
                 # Lines that libgit2 reads in another way than Git, or that make it crash or never finish.
                 ({".gitignore": "bin\\\na.py\n"}, "a.py"), ({".gitignore": "a.py\n!a.py\t\n"}, "a.py"), ({".gitignore": "a.py\n!a.py\r\r\n"}, "a.py"),
                 ({".gitignore": "a.py\n!a.py\\/\n"}, "a.py"), ({exclude: "\ufeffa.py\n"}, "a.py"), ({".gitignore": "\fa\na.py\n"}, "a.py"),
                 ({exclude: "!\v\na.py\n"}, "a.py"), ({".gitignore": "*.py\n!//\n"}, "a.py"), ({"src/.gitignore": "*.py\n!\\\r\n"}, "src/a.py"),
                 ({exclude: "*.py\n!\\/ \n"}, "a.py"), ({".gitignore": "s**/**/*.py\n"}, "src/deep/a.py"),
                 ({".gitignore": "*.py\n\r!//\n"}, "a.py"), ({exclude: "*.py\n\r\r!//\n"}, "a.py"), ({"src/.gitignore": "*.py\r\n\r!\\/\r\n"}, "src/a.py")]
        for rules, name in cases:
            for config in ("", "[core]\n\tignorecase = true\n"):
                with self.subTest(rules, config=config):
                    self.assertIn(name, self.compare_with_git(rules, config)[0])
                    self.slice("--path", name, error="blocked_path")
        # Git 2.52 and later exclude src/a.py here, and earlier ones do not. The form feed keeps libgit2 from reading the files itself.
        self.compare_with_git({".gitignore": "/*\n!/s**/**\n", exclude: "\fq\n"})
        self.slice("--path", "src/a.py", error="blocked_path")
        # A rule that includes a file again still works, in the same file and in one below.
        for rules in ({".gitignore": "*.py\n!a.py\n"}, {".gitignore": "*.py\n", "src/.gitignore": "!a.*\n"}, {".gitignore": "*\n!*/\n!a.py\n"}):
            with self.subTest(rules):
                ignored, left_out = self.compare_with_git(rules)
                self.assertEqual("src/a.py" in left_out, "src/a.py" in ignored)

    def test_the_ignore_file_of_the_user_is_read_as_git_does(self):
        home, other = self.base / "home", self.base / "other"
        for folder in (home / ".config/git", other / "git"):
            folder.mkdir(parents=True)
        file, exclude = home / ".config/git/ignore", ".git/info/exclude"
        with unittest.mock.patch.dict(os.environ, HOME=str(home).replace("\\", "/"), XDG_CONFIG_HOME=""):
            os.environ.pop("GIT_CONFIG_GLOBAL", None)
            # libgit2 never finishes with the first two, and reads the third in another way than Git.
            for text in ("\va\na.py\n", "\f\na.py\n", "bin\\\na.py\n", "!//\na.py\n", "a.py"):
                with self.subTest(text):
                    file.write_bytes(text.encode())
                    self.assertIn("a.py", self.compare_with_git({})[0])
                    self.assertIn("a.py", self.compare_with_git({".gitignore": "!B.py\n", exclude: "!q*\n"})[0])
                    for rules in ({".gitignore": "!a.py\n"}, {exclude: "!a.py\n"}):
                        self.assertNotIn("a.py", self.compare_with_git(rules)[1])
            file.unlink()
            file.symlink_to(self.base / "rules")
            # Git for Windows cannot use a symlink as core.excludesFile.
            if os.name != "nt":
                self.assertEqual(self.compare_with_git({})[1], set())
            (self.base / "rules").write_text("a.py\n")
            if os.name != "nt":
                self.assertIn("a.py", self.compare_with_git({})[0])
            else:
                # Git for Windows cannot read a symlink exclude file, so rebuild a clean tree
                # and ask repomem alone.
                shutil.rmtree(self.root)
                self.root.mkdir()
                subprocess.run(["git", "init", "-q", self.root], check=True)
                for name in self.TREE:
                    self.write(name, "x = 1\n")
                out = {entry["path"] for entry in self.cli("status", "--excluded")["excluded_entries"]}
                self.assertIn("a.py", out)
            (other / "git/ignore").write_text("B.py\n")
            os.environ["XDG_CONFIG_HOME"] = str(other).replace("\\", "/")
            ignored, left_out = self.compare_with_git({})
            self.assertIn("B.py", ignored)
            self.assertNotIn("a.py", left_out)
            (other / "git/ignore").unlink()
            if hasattr(os, "mkfifo"):
                os.mkfifo(other / "git/ignore")     # Git waits for it, so it is not asked.
                self.cli("status")
                (other / "git/ignore").unlink()
            (other / "git/ignore").symlink_to(os.devnull)
            if os.name != "nt":
                self.assertEqual(self.compare_with_git({})[1], set())
            else:
                self.cli("status")
            # Files that this one excludes are not returned because it is too large or not text.
            os.environ["XDG_CONFIG_HOME"] = ""
            for text in ("a.py\n" + "#\n" * (1 << 19), "a.py\n\0", "**/" * 6 + "a.py"):
                (self.base / "rules").write_text(text)
                self.assertIn("~/.config/git/ignore", self.slice("--path", "a.py", error="invalid_user_ignore")["message"])

    def test_global_ignore_settings_are_read_as_git_does(self):
        """core.excludesFile and a global core.ignorecase follow Git. Includes and unreadable files fail closed."""
        home = self.base / "home"
        home.mkdir()
        named, other = self.base / "named-ignore", self.base / "other-ignore"
        named.write_text("a.py\n")
        other.write_text("B.py\n")
        env = dict(HOME=str(home), XDG_CONFIG_HOME="", GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="")
        with unittest.mock.patch.dict(os.environ, env, clear=False):
            os.environ.pop("GIT_CONFIG_COUNT", None)
            os.environ.pop("GIT_CONFIG_GLOBAL", None)
            os.environ.pop("GIT_CONFIG_PARAMETERS", None)
            (home / ".config").mkdir()
            (home / ".config/git").mkdir()
            (home / ".config/git/ignore").write_text("note.md\n")
            (home / ".gitconfig").write_text(f"[core]\n\texcludesFile = {named.as_posix()}\n")
            ignored, left_out = self.compare_with_git({})
            self.assertIn("a.py", ignored)
            self.assertNotIn("note.md", left_out)
            self.assertIn("a.py", left_out)
            (home / ".gitconfig").write_text("[core]\n\tignorecase = true\n")
            self.write(".gitignore", "*.LOCAL.py\n")
            # compare_with_git rebuilds the repository, so write the rule through it.
            ignored, left_out = self.compare_with_git({".gitignore": "*.LOCAL.py\n"})
            self.assertIn("x.local.py", ignored)
            self.assertIn("x.local.py", left_out)
            (home / ".gitconfig").write_text("[core]\n\tignorecase = true\n")
            with open(self.root / ".git/config", "a", encoding="utf-8") as file:
                file.write("[core]\n\tignorecase = false\n")
            ignored, left_out = self.compare_with_git({".gitignore": "*.LOCAL.py\n"}, "[core]\n\tignorecase = false\n")
            self.assertNotIn("x.local.py", ignored)
            os.environ["GIT_CONFIG_COUNT"] = "1"
            os.environ["GIT_CONFIG_KEY_0"] = "core.excludesFile"
            os.environ["GIT_CONFIG_VALUE_0"] = str(other)
            ignored, left_out = self.compare_with_git({})
            self.assertIn("B.py", ignored)
            self.assertIn("B.py", left_out)
            os.environ.pop("GIT_CONFIG_COUNT")
            (home / ".gitconfig").write_text("[include]\n\tpath = more\n")
            (home / "more").write_text(f"[core]\n\texcludesFile = {named.as_posix()}\n")
            ignored, left_out = self.compare_with_git({})
            self.assertEqual(left_out, set(self.TREE))
            (home / ".gitconfig").write_text("[core]\n\tignorecase = false\n")
            if os.name == "nt":
                # chmod(0) does not deny read on Windows. Git for Windows also refuses to
                # start when the global config cannot be read, so the repository is made first.
                shutil.rmtree(self.root)
                self.root.mkdir()
                subprocess.run(["git", "init", "-q", self.root], check=True)
                for name in self.TREE:
                    self.write(name, "x = 1\n")
                self.write(".gitignore", "*.LOCAL.py\n")
                # tempfile directories grant OWNER RIGHTS. Everyone:(RD) still denies read,
                # and the deny can be removed afterwards.
                subprocess.run(["icacls", str(home / ".gitconfig"), "/deny", "Everyone:(RD)"],
                               check=True, capture_output=True)
                try:
                    out = {entry["path"] for entry in self.cli("status", "--excluded")["excluded_entries"]}
                    left_out = {name for name in self.TREE if any(name == path or name.startswith(path + "/") for path in out)}
                    self.assertEqual(left_out, set(self.TREE))
                finally:
                    subprocess.run(["icacls", str(home / ".gitconfig"), "/remove:d", "Everyone"],
                                   check=True, capture_output=True)
            else:
                (home / ".gitconfig").chmod(0)
                try:
                    ignored, left_out = self.compare_with_git({".gitignore": "*.LOCAL.py\n"})
                    self.assertEqual(left_out, set(self.TREE))
                finally:
                    (home / ".gitconfig").chmod(0o644)

    def test_git_config_parameters_are_read_as_git_does(self):
        """GIT_CONFIG_PARAMETERS follows Git, including quotes, several settings, override order, and a malformed value."""
        home = self.base / "home"
        home.mkdir()
        named, other = self.base / "named-ignore", self.base / "other ignore"
        named.write_text("a.py\n")
        other.write_text("B.py\n")
        env = dict(HOME=str(home), XDG_CONFIG_HOME="", GIT_CONFIG_NOSYSTEM="1")
        with unittest.mock.patch.dict(os.environ, env, clear=False):
            os.environ.pop("GIT_CONFIG_COUNT", None)
            os.environ.pop("GIT_CONFIG_GLOBAL", None)
            os.environ.pop("GIT_CONFIG_PARAMETERS", None)
            (home / ".gitconfig").write_text(f"[core]\n\texcludesFile = {named.as_posix()}\n")
            os.environ["GIT_CONFIG_PARAMETERS"] = f"'core.excludesFile'='{other.as_posix()}'"
            ignored, left_out = self.compare_with_git({})
            self.assertIn("B.py", ignored)
            self.assertIn("B.py", left_out)
            self.assertNotIn("a.py", left_out)
            os.environ["GIT_CONFIG_PARAMETERS"] = f"'core.excludesFile={other.as_posix()}'"
            ignored, left_out = self.compare_with_git({})
            self.assertIn("B.py", ignored)
            self.assertIn("B.py", left_out)
            os.environ["GIT_CONFIG_PARAMETERS"] = f"'core.excludesFile'='{other.as_posix()}' 'core.ignorecase'='true'"
            ignored, left_out = self.compare_with_git({".gitignore": "*.LOCAL.py\n"})
            self.assertIn("B.py", ignored)
            self.assertIn("x.local.py", ignored)
            self.assertIn("B.py", left_out)
            self.assertIn("x.local.py", left_out)
            (home / ".gitconfig").write_text("[core]\n\tignorecase = false\n")
            os.environ["GIT_CONFIG_PARAMETERS"] = "'core.ignorecase=true'"
            ignored, left_out = self.compare_with_git({".gitignore": "*.LOCAL.py\n"})
            self.assertIn("x.local.py", ignored)
            self.assertIn("x.local.py", left_out)
            (home / ".gitconfig").write_text(f"[core]\n\texcludesFile = {named.as_posix()}\n")
            os.environ["GIT_CONFIG_COUNT"] = "1"
            os.environ["GIT_CONFIG_KEY_0"] = "core.excludesFile"
            os.environ["GIT_CONFIG_VALUE_0"] = named.as_posix()
            os.environ["GIT_CONFIG_PARAMETERS"] = f"'core.excludesFile'='{other.as_posix()}'"
            ignored, left_out = self.compare_with_git({})
            self.assertIn("B.py", ignored)
            self.assertNotIn("a.py", ignored)
            self.assertIn("B.py", left_out)
            os.environ.pop("GIT_CONFIG_COUNT")
            os.environ.pop("GIT_CONFIG_KEY_0")
            os.environ.pop("GIT_CONFIG_VALUE_0")
            os.environ.pop("GIT_CONFIG_PARAMETERS")
            shutil.rmtree(self.root)
            self.root.mkdir()
            subprocess.run(["git", "init", "-q", self.root], check=True)
            for name in self.TREE:
                self.write(name, "x = 1\n")
            os.environ["GIT_CONFIG_PARAMETERS"] = "core.excludesFile=" + named.as_posix()
            git = subprocess.run(["git", "-C", self.root, "check-ignore", "-z", "--stdin"],
                                 input="\0".join(self.TREE).encode(), capture_output=True)
            self.assertEqual(git.returncode, 128)
            out = {entry["path"] for entry in self.cli("status", "--excluded")["excluded_entries"]}
            left_out = {name for name in self.TREE if any(name == path or name.startswith(path + "/") for path in out)}
            self.assertEqual(left_out, set(self.TREE))
            self.slice("--path", "a.py", error="blocked_path")

    def test_repeated_globstar_rules_stay_fast(self):
        deep = "/".join(f"d{i}" for i in range(80))
        self.write(deep + "/a.py", "x = 1\n")
        self.write("keep.py", "y = 2\n")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        self.write(".gitignore", "**/" * 5 + "nomatch\n")
        begin = time.monotonic()
        self.assertEqual(self.slice("--path", "keep.py")["path"], "keep.py")
        self.assertEqual(self.slice("--path", deep + "/a.py")["path"], deep + "/a.py")
        self.assertLess(time.monotonic() - begin, 10)
        self.write(".gitignore", "**/" * 5 + "a.py\n")
        self.slice("--path", deep + "/a.py", error="blocked_path")
        self.assertEqual(self.slice("--path", "keep.py")["path"], "keep.py")

    def test_a_rule_that_takes_too_long_is_refused(self):
        self.write("a/" * 30 + "a.py", "x = 1\n")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        for name in (".gitignore", "a/.gitignore", ".git/info/exclude"):
            for text in ("**/" * 100000 + "q", "!/" + "**/*/" * 6, "x\n" + "***\\/" * 6 + "q"):
                with self.subTest(name, text=text[:20]):
                    self.write(name, text)
                    problem = self.cli("status", error="invalid_ignore")
                    self.assertEqual((problem["path"], problem["line"]), (name, 2 if text.startswith("x") else 1))
                    self.assertIn(f'"{name}"', problem["message"])
                    self.assertNotIn("help", problem)
                    self.assertNotIn("*q", json.dumps(problem))
            self.write(name, "#" + "**/" * 9 + "\n" + "**/" * 5 + "q\n**/*.log/**\n")
            self.cli("status")

    def test_an_ignore_file_is_named_without_raw_characters(self):
        folder = "right\u202eleft\x7f\x1b[31m \u00e9"
        if os.name == "nt":
            self.skipTest("Windows cannot create a directory whose name has control characters")
        self.write(folder + "/.gitignore", "**/" * 6 + "q\n")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        out = self.run_cli("status").stderr
        self.assertTrue(out.isascii() and out.decode()[:-1].isprintable(), out)
        self.assertEqual(json.loads(out)["path"], folder + "/.gitignore")
        call = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "context", "arguments": {"task": "x"}}}
        start = {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}}
        lines = [start, {"jsonrpc": "2.0", "method": "notifications/initialized"}, call]
        out = subprocess.run(self.command("mcp"), input="".join(json.dumps(line) + "\n" for line in lines).encode(), capture_output=True, timeout=30).stdout
        self.assertTrue(out.isascii() and all(line.isprintable() for line in out.decode().splitlines()), out)
        self.assertEqual(json.loads(out.splitlines()[-1])["error"]["data"]["path"], folder + "/.gitignore")

    def test_lines_that_libgit2_would_join(self):
        # It reads a line that ends in a backslash together with the next one, which has a limit of its own.
        shapes = {"stack": "[n\\\n#]/" + "**/" * 100000 + "q\n", "time": ("**/" * 5 + "[n\\\n]/") * 40 + "q\n",
                  "comments": "x\\\n" + "".join("#" + "**/" * 50 + "\\\n" for _ in range(40)) + "q\n"}
        inside = "n/" * 40
        self.write(inside + "a.py", "x = 1\n")
        self.write(inside + "b.py", "x = 1\n")
        subprocess.run(["git", "init", "-q", self.root], check=True)
        for name in (".gitignore", "n/.gitignore", ".git/info/exclude"):
            for shape, text in shapes.items():
                with self.subTest(name, shape=shape):
                    self.write(name, text + "b.py\n")
                    begin = time.monotonic()
                    self.assertEqual(self.slice("--path", inside + "a.py")["lines"], 1)
                    self.slice("--path", inside + "b.py", error="blocked_path")
                    self.assertLess(time.monotonic() - begin, 10)
            self.write(name, "")

    def test_random_ignore_files_against_git(self):
        chance = random.Random(7)
        words = ["src", "Lib", "deep", "a b", "a.py", "B.py", "note.md", "*", "**", "*.py", "*.md", "?.py", "[ab].py", "[!a]*", "[[:upper:]]*",
                 "*o*", "x*", "*.l*.py", "q\\!.py", "\\[z\\].py", "\\", "", "\t", "\f", "[", "]"]

        def rule():
            text = "/".join(chance.choice(words[:20] if chance.random() < .9 else words) for _ in range(chance.choice((1, 1, 1, 2, 3))))
            text = text.swapcase() if chance.random() < .2 else text
            return (chance.choice(("", "", "!")) + chance.choice(("", "", "", "/", "**/")) + text +
                    chance.choice(("", "", "", "", "/", "/**", " ", "\\", "\t")) + chance.choice(("\n", "\n", "\n", "\r\n")))

        found = 0
        for number in range(120):
            rules = {name: "".join(rule() for _ in range(chance.randint(1, 5)))
                     for name in (".gitignore", "src/.gitignore", "src/deep/.gitignore", "Lib/.gitignore", ".git/info/exclude") if chance.random() < .6}
            found += len(self.compare_with_git(rules, chance.choice(("", "[core]\n\tignorecase = true\n", "[include]\n\tpath = case\n")))[0])
        self.assertGreater(found, 500)

        home = self.base / "rand-home"
        home.mkdir()
        named = self.base / "rand-ignore"
        env = dict(HOME=str(home), XDG_CONFIG_HOME="", GIT_CONFIG_NOSYSTEM="1")
        with unittest.mock.patch.dict(os.environ, env, clear=False):
            os.environ.pop("GIT_CONFIG_COUNT", None)
            os.environ.pop("GIT_CONFIG_GLOBAL", None)
            os.environ.pop("GIT_CONFIG_PARAMETERS", None)
            extra = 0
            for number in range(1000):
                named.write_text("".join(rule() for _ in range(chance.randint(1, 4))))
                (home / ".gitconfig").write_text(chance.choice((
                    "",
                    "[core]\n\tignorecase = true\n",
                    f"[core]\n\texcludesFile = {named.as_posix()}\n",
                    f"[core]\n\tignorecase = true\n\texcludesFile = {named.as_posix()}\n")))
                rules = {name: "".join(rule() for _ in range(chance.randint(1, 4)))
                         for name in (".gitignore", "src/.gitignore", ".git/info/exclude") if chance.random() < .6}
                extra += len(self.compare_with_git(rules, chance.choice(("", "[core]\n\tignorecase = false\n")))[0])
            self.assertGreater(extra, 500)

    def test_other_spellings_of_a_path_are_refused(self):
        """Some file systems open a file by names that it does not have."""
        self.write(".gitignore", "ignored.py\n")
        text = "def run():\n    return 'inside'\n"
        for name in ("ignored.py", "server.pem", ".hidden.py", "vendor/a.py", "caf\u00e9/ok.py"):
            self.write(name, text)
        (self.base / "outside.py").write_text(text)
        (self.root / "link.py").symlink_to(self.base / "outside.py")
        (self.root / "linked").symlink_to(self.base)
        self.assertEqual(self.slice("--symbol", "run")["path"], "caf\u00e9/ok.py")
        for path in ("IGNORED.py", "Server.PEM", ".HIDDEN.py", "VENDOR/a.py", "LINK.py", "Linked/outside.py", "CAF\u00c9/ok.py",
                     "cafe\u0301/ok.py", "ignored.py/..namedfork/data", "../ROOT/ignored.py", f"{self.root}/ignored.py",
                     f"{self.base.resolve()}/outside.py"):
            for more in ([], ["--line", 1]):
                self.slice("--path", path, *more, error="blocked_path")

    def test_a_link_that_is_swapped_in_is_never_followed(self):
        path = self.write("a.py", "def run():\n    return 'inside'\n")
        outside = self.base / "outside.py"
        outside.write_text("def run():\n    return 'outside'\n")
        done = threading.Event()

        def swap():
            spare = self.root / "spare"
            while not done.is_set():
                spare.symlink_to(outside)
                os.replace(spare, path)
                spare.write_text("def run():\n    return 'inside'\n")
                os.replace(spare, path)

        thread = threading.Thread(target=swap)
        thread.start()
        try:
            for _ in range(60):
                result = self.run_cli("slice", "--symbol", "run")
                self.assertNotIn(b"'outside'", result.stdout + result.stderr)
                if result.returncode:
                    self.assertIn(json.loads(result.stderr)["error"], ("snapshot_changed", "symbol_not_found", "blocked_path"))
        finally:
            done.set()
            thread.join()

    def test_arguments_that_do_not_fit_together(self):
        self.write("a.py", "def run():\n    pass\n")
        for args in ([], ["--line", 1], ["--path", "a.py", "--symbol", "run", "--line", 1],
                     ["--path", "a.py", "--end-line", 2], ["--path", "a.py", "--line", 2, "--end-line", 1],
                     ["--path", "a.py", "--outer", 1], ["--path", "a.py", "--include", "callers"],
                     ["--symbol", "run", "--include", "nothing"],
                     ["--path", "a.py", "--line", 1, "--end-line", 2, "--outer", 1]):
            self.slice(*args, error="invalid_arguments")
        self.assertIn("callers", self.call("read_symbol", symbol="run", include=["x"], error="invalid_arguments")["message"])

    def test_reading_leaves_the_index_alone(self):
        self.write("a.py", "def run():\n    pass\n")
        generation = self.cli("status")["generation"]
        self.write("b.py", "def run_two():\n    run()\n")
        self.assertEqual(self.slice("--symbol", "run", "--include", "callers")["callers"][0]["path"], "b.py")
        self.assertNotEqual(self.cli("status")["generation"], generation)
        self.assertEqual(self.slice("--symbol", "run_two")["text"], "def run_two():\n    run()")

    def test_the_header_of_a_file_without_a_known_language_is_empty(self):
        self.write("notes.txt", "import x\n\nthree\nfour\n")
        asked = {"path": "notes.txt", "line": 3, "end_line": 3, "include": ["header"]}
        answer = self.slice("--path", "notes.txt", "--line", 3, "--end-line", 3, "--include", "header")
        self.assertEqual((answer["text"], answer["header"]), ("three", []))
        first, second = self.session([("tools/call", {"name": "read_symbol", "arguments": asked})] * 2)
        self.assertEqual(json.loads(first["result"]["content"][0]["text"]), answer)
        self.assertIn("result", second)

    def test_callees_leave_out_those_of_a_nested_function(self):
        self.write("a.py", "def outer():\n    def inner():\n        return target()\n    return other()\n\ndef target():\n    return 1\n\ndef other():\n    return 2\n")
        self.write("b.js", "function outside() {\n  const inside = () => {\n    return goal();\n  };\n  return another();\n}\nfunction goal() {}\nfunction another() {}\n")
        for symbol, called in (("outer", ["other"]), ("inner", ["target"]), ("outside", ["another"]), ("inside", ["goal"])):
            self.assertEqual([c["symbol"] for c in self.slice("--symbol", symbol, "--include", "callees")["callees"]], called, symbol)
            self.assertEqual([c["symbol"] for c in self.cli("impact", "--symbol", symbol, "--hops", 1)["callees"]], called, symbol)


if __name__ == "__main__":
    unittest.main()
