"""What the secret filter excludes, what it must leave alone, that an excluded file leaves no text behind, and the
list of excluded entries.

Every credential here is made up and put together at run time, so this file has none in it.
Set BRANCHLORE_PREVIOUS_EXE to an earlier build to run the test that shares a database with it.
"""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

EXE = sys.argv.pop(1)
PREVIOUS = os.environ.get("BRANCHLORE_PREVIOUS_EXE")
PASS, TOKEN, SECRET, KEY = "pass" + "word", "tok" + "en", "sec" + "ret", "api" + "_key"
MIXED = "fAkEvAl" + "xQzWpRtKjHg"        # Mixed case without a two-digit run, so it could be a name.
WORDS = "fake" + "phrase" + "only"
DIGITS = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"


class SecretFilter(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root, self.state = Path(tmp.name) / "source", Path(tmp.name) / "state"
        self.root.mkdir()

    def run_cli(self, op, *args, exe=EXE):
        result = subprocess.run([exe, op, "--root", str(self.root), "--state-dir", str(self.state), *args],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def excluded(self, files):
        """The labels of the files that a scan excludes, from {label: (file name, text)}."""
        for number, (name, text) in enumerate(files.values()):
            folder = self.root / f"case{number}"
            folder.mkdir()
            (folder / name).write_text(f"{text}\nmarkerline\n")
        return {label for number, label in enumerate(files) if not self.indexed(f"case{number}")}

    def indexed(self, scope):
        result = subprocess.run([EXE, "context", "--root", str(self.root), "--state-dir", str(self.state), "--task",
                                 "markerline", "--compact", "--scope", scope], capture_output=True, text=True, timeout=30)
        if result.returncode:
            self.assertIn('"invalid_scope"', result.stderr)
        return result.returncode == 0

    def hides(self, files):
        self.assertEqual(set(files) - self.excluded(files), set(), "still indexed")

    def keeps(self, files):
        self.assertEqual(self.excluded(files), set(), "excluded")

    def test_unquoted_random_tokens(self):
        self.hides({
            "python": ("a.py", f"{TOKEN} = {MIXED}"),
            "text": ("a.txt", f"{PASS}: {MIXED}"),
            "after a dot": ("a.md", f"{TOKEN}={MIXED}.part"),
            "camelCase name": ("a.txt", f"db{PASS.title()}={MIXED}"),
        })

    def test_unquoted_words_in_scripts_are_text(self):
        value = "FakePhrase" + "Only"
        self.hides({
            "shell": ("a.sh", f"DB_{PASS.upper()}={value}"),
            "makefile": ("Makefile", f"{TOKEN.upper()} := {value}"),
            "dockerfile": ("Dockerfile", f"ENV {TOKEN.upper()}={value}"),
            "camelCase name in YAML": ("a.yaml", f"db{PASS.title()}: {value}"),
        })

    def test_other_assignment_signs(self):
        self.hides({
            "go": ("a.go", f'{PASS} := "{WORDS}"'),
            "go raw": ("a.go", f"{TOKEN} := `{WORDS}`"),
            "php": ("a.php", f"'{PASS}' => '{WORDS}',"),
            "ruby": ("a.rb", f':{SECRET} => "{WORDS}"'),
        })

    def test_typed_assignments(self):
        self.hides({
            "python": ("a.py", f'{PASS}: str = "{WORDS}"'),
            "python generic": ("a.py", f'{TOKEN}: Optional[Dict[str, str]] = "{WORDS}"'),
            "typescript": ("a.ts", f"const {TOKEN}: string | null = '{WORDS}'"),
            "typescript optional": ("a.ts", f"{SECRET}?: string = '{WORDS}'"),
            "rust": ("a.rs", f"const {TOKEN.upper()}: &'static str = \"{WORDS}\";"),
            "kotlin": ("a.kt", f'val {PASS}: String? = "{WORDS}"'),
            "go": ("a.go", f'var {PASS} string = "{WORDS}"'),
            "c array": ("a.c", f'char {PASS}[64] = "{WORDS}";'),
        })

    def test_string_forms(self):
        self.hides({
            "bytes": ("a.py", f'{PASS} = b"{WORDS}"'),
            "raw bytes": ("a.py", f"{PASS} = rb'{WORDS}'"),
            "f-string": ("a.py", f'{PASS} = f"{WORDS}{{suffix}}"'),
            "rust raw": ("a.rs", f'let {TOKEN} = r#"{WORDS}"#;'),
            "c# verbatim": ("a.cs", f'var {PASS} = @"{WORDS}";'),
            "c++ wide": ("a.cpp", f'auto {PASS} = L"{WORDS}";'),
            "triple": ("a.py", f'{PASS} = """{WORDS}"""'),
            "triple on its own line": ("a.py", f"{SECRET} = '''\n    {WORDS}\n'''"),
            "backtick": ("a.js", f"const {TOKEN} = `{WORDS}`"),
            "backtick with a variable": ("a.js", f"const {TOKEN} = `{WORDS}${{suffix}}`"),
        })

    def test_camel_case_names(self):
        self.hides({
            "db": ("a.js", f'db{PASS.title()} = "{WORDS}"'),
            "acronym": ("a.cs", f'DB{PASS.title()} = "{WORDS}"'),
            "json": ("a.json", f'{{"access{TOKEN.title()}": "{WORDS}"}}'),
            "api key": ("a.ts", f"stripeApi{'Key'}: '{WORDS}'"),
        })

    def test_provider_tokens(self):
        body = DIGITS * 2
        tokens = {
            "xox" + "b-": 40, "xox" + "p-": 40, "xap" + "p-": 40, "sk_" + "live_": 24, "rk_" + "test_": 24,
            "whs" + "ec_": 32, "AI" + "za": 35, "GOC" + "SPX-": 28, "glp" + "at-": 20, "np" + "m_": 36,
            "pypi-" + "AgE": 60, "h" + "f_": 34, "dckr" + "_pat_": 27, "dop" + "_v1_": 64, "shp" + "at_": 32,
        }
        files = {prefix: ("a.py", f'send("{prefix}{body[:size]}")') for prefix, size in tokens.items()}
        files["sendgrid"] = ("a.py", f'send("{"S" + "G"}.{body[:22]}.{body[:43]}")')
        files["slack webhook"] = ("a.py", f'post("https://hooks.slack' + f'.com/services/T{body[:9]}/B{body[:9]}/{body[:24]}")')
        self.hides(files)

    def test_look_alikes_stay_indexed(self):
        body = DIGITS * 2
        self.keeps({
            "camelCase value": ("a.py", f"{PASS} = dbPassword\n{TOKEN} = requestTokenFromUser\n{SECRET} = getDbSecretKey"),
            "dotted value": ("a.js", f"{TOKEN} = response.accessTokenValue\n{SECRET} = this.config.clientSecret"),
            "variables after other signs": ("a.go", f"{TOKEN} := parser.NextToken()\n{PASS} := userInput"),
            "variables after an arrow": ("a.php", f"'{PASS}' => $request->input,\n'{TOKEN}' => $csrf,"),
            "arrow functions": ("a.js", f"list.map({TOKEN} => `<li>${{{TOKEN}}}</li>`)"),
            "types only": ("a.ts", f"interface A {{ {TOKEN}: string; access{TOKEN.title()}: string | undefined }}"),
            "typed parameters": ("a.rs", f"fn f({TOKEN}: &'static str, other: &'static str) {{}}"),
            "typed call": ("a.py", f"{TOKEN}: str = load_value(name)"),
            "typed placeholder": ("a.py", f'{PASS}: str = "changeme"'),
            "scope": ("a.php", f"Csrf{TOKEN.title()}::using('something')"),
            "comparison": ("a.js", f'if (next{TOKEN.title()} == "identifier") {{}}'),
            "empty triple": ("a.py", f'{PASS} = """"""'),
            "other words": ("a.py", f'{TOKEN}izer = "{WORDS}"\n{TOKEN}s = "{WORDS}"\n{PASS}less = "{WORDS}"'),
            "scripts": ("a.sh", f"{TOKEN.upper()}=${{INPUT_VALUE}}\n{PASS.upper()}=$OTHER_VALUE"),
            "masked examples": ("a.md", f'{"xox" + "b-"}{"x" * 12}-{"x" * 24}\n{"sk_" + "test_"}{"X" * 24}'),
            "longer names": ("a.py", f'my_{"np" + "m_"}{body[:36]} = 1\n{"np" + "m_"}install_all_of_the_packages_in_the_tree = 1'),
        })

    def test_hostile_input_is_quick(self):
        size = 4 * 1024 * 1024 - 64
        begin = "-----" + "BEGIN "
        for unit in ("http://a ", "eyJ", "eyJ.", begin, f"{TOKEN}=(", f"{TOKEN}=a.b(", f'{TOKEN}=f"', f"{TOKEN}:=",
                     f'{TOKEN}="""', f"{TOKEN}=`${{", f"a{TOKEN.title()}=x ", f"{PASS}: List[", f"a{TOKEN.title()}=(", f"{PASS}: a",
                     "SG."):
            for name in ("a.py", "a.sh"):
                with self.subTest(unit, name=name):
                    path = self.root / name
                    path.write_text((unit * (size // len(unit) + 1))[:size] + "\n")
                    started = time.monotonic()
                    self.run_cli("status")
                    self.assertLess(time.monotonic() - started, 20)
                    path.unlink()

    def leftovers(self, value):
        return sum(path.read_bytes().lower().count(value.lower().encode())
                   for path in self.state.rglob("*") if path.is_file())

    def excluded_later(self, first):
        """`first` indexes a file. This build then finds a secret in it, or in the same bytes under stricter rules."""
        target = self.root / "a.go"
        plain, hidden = f'other := "{WORDS}"\n', f'{PASS} := "{WORDS}"\n'
        target.write_text(hidden if first != EXE else plain)
        (self.root / "b.go").write_text("package main\n")
        query = ("context", "--task", WORDS, "--delta", "on", "--budget-bytes", "8192")
        self.assertIn(WORDS, self.run_cli(*query, exe=first).split('"evidence"')[1])
        self.assertGreater(self.leftovers(WORDS), 0)
        target.write_text(hidden)
        packet = json.loads(self.run_cli("context", "--task", WORDS, "--budget-bytes", "8192"))
        self.assertEqual([e for e in packet["evidence"] if e["path"] == "a.go"], [])
        self.assertEqual(self.leftovers(WORDS), 0)

    def test_newly_excluded_file_leaves_no_text(self):
        self.excluded_later(EXE)

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_upgrade_removes_what_the_previous_build_indexed(self):
        self.excluded_later(PREVIOUS)
        # The previous build indexes it again, and this one removes it again.
        self.run_cli("index", exe=PREVIOUS)
        self.assertGreater(self.leftovers(WORDS), 0)
        self.run_cli("index")
        self.assertEqual(self.leftovers(WORDS), 0)

    def erases(self):
        """Whether a `status` rewrote the database file: None if it did not try."""
        result = subprocess.run([EXE, "status", "--root", str(self.root), "--state-dir", str(self.state)], text=True,
                                capture_output=True, timeout=30, env=dict(os.environ, BRANCHLORE_PROFILE="1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        done = [line for line in result.stderr.splitlines() if line.startswith("profile_erase")]
        return done[0] == "profile_erase done=1" if done else None

    def database(self):
        db = sqlite3.connect(next(self.state.rglob("index.sqlite")), isolation_level=None)
        self.addCleanup(db.close)
        return db

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_first_run_after_an_upgrade_erases_what_was_already_removed(self):
        target = self.root / "a.go"
        target.write_text(f'other := "{WORDS}"\n')
        (self.root / "b.go").write_text("package main\n")
        self.run_cli("index", exe=PREVIOUS)
        # The previous build excludes the file itself, so this build finds nothing that has to leave the index.
        target.write_text(f'{PASS} = "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        db = self.database()
        db.execute("INSERT INTO decisions(id,status,lineage,snapshot,proposal,fingerprints) "
                   "VALUES('d','needs_review','files','','{}','{}')")
        db.execute("INSERT INTO reports VALUES('r','s','{}')")
        kept = [db.execute(f"SELECT * FROM {table}").fetchall() for table in ("decisions", "reports")]
        self.assertEqual(db.execute("SELECT count(*) FROM docs WHERE path='a.go'").fetchone(), (0,))
        self.assertGreater(self.leftovers(WORDS), 0)
        before = db.execute("SELECT snapshot,generation FROM meta").fetchone()
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)
        self.assertEqual(db.execute("SELECT snapshot,generation FROM meta").fetchone(), before)
        self.assertEqual(db.execute("PRAGMA user_version").fetchone(), (5,))
        self.assertEqual([db.execute(f"SELECT * FROM {table}").fetchall() for table in ("decisions", "reports")], kept)
        self.assertIsNone(self.erases())
        # The previous build still opens and changes the database. After that, this one erases once more.
        target.write_text(f'other := "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        self.assertEqual(db.execute("SELECT count(*) FROM docs WHERE path='a.go'").fetchone(), (1,))
        target.write_text(f'{PASS} = "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        self.assertGreater(self.leftovers(WORDS), 0)
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)
        self.assertIsNone(self.erases())

    def test_erasing_is_only_recorded_when_it_finished(self):
        (self.root / "a.go").write_text("package main\n")
        self.assertIsNone(self.erases())  # Nothing can be left in a new database.
        db, reader = self.database(), self.database()

        def pending():
            self.assertEqual(db.execute("SELECT staged_digest FROM meta").fetchone(), ("",))

        def read():
            reader.execute("BEGIN")
            reader.execute("SELECT count(*) FROM spans").fetchall()

        # Without a log, a reader blocks the commit too, and the whole command fails.
        db.execute("UPDATE meta SET staged_digest=''")
        read()
        result = subprocess.run([EXE, "status", "--root", str(self.root), "--state-dir", str(self.state)],
                                capture_output=True, text=True, timeout=30)
        self.assertIn('"storage_unavailable"', result.stderr)
        pending()
        reader.execute("COMMIT")
        self.assertIs(self.erases(), True)
        # With one, the command works, but the old pages cannot be dropped while the reader needs them.
        self.assertEqual(db.execute("PRAGMA journal_mode=wal").fetchone(), ("wal",))
        db.execute("UPDATE meta SET staged_digest=''")
        read()
        for _ in range(2):
            self.assertIs(self.erases(), False)
            pending()
        reader.execute("COMMIT")
        self.assertIs(self.erases(), True)
        self.assertIsNone(self.erases())

    def test_erasing_covers_unused_space_and_the_log(self):
        (self.root / "a.go").write_text(f'other := "{WORDS}"\n')
        (self.root / "kept.go").write_text("package main\n")
        self.run_cli("index")
        db = self.database()
        db.execute("PRAGMA journal_mode=wal")
        db.execute("PRAGMA secure_delete=off")
        db.execute("CREATE TABLE junk AS SELECT hex(randomblob(2000)) || ? AS text", (WORDS,))
        db.execute("DROP TABLE junk")
        (self.root / "a.go").write_text(f'{PASS} = "{WORDS}"\n')
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)

    def test_only_exclusions_rewrite_the_database(self):
        folder = self.root / "folder"
        folder.mkdir()
        for name in ("one.go", "two.go", "folder/three.go"):
            (self.root / name).write_text(f'other := "{WORDS}"\n')
        self.assertIsNone(self.erases())
        (self.root / "one.go").write_text("package main\n")
        self.assertIsNone(self.erases())
        (self.root / "one.go").unlink()
        self.assertIsNone(self.erases())
        (folder / ".git").mkdir()
        self.assertIs(self.erases(), True)
        (self.root / "two.go").unlink()
        self.assertIsNone(self.erases())
        self.assertEqual(self.leftovers(WORDS), 0)

    def listed(self):
        out = self.run_cli("status", "--excluded")
        self.assertTrue(out.isascii() and out.rstrip("\n").isprintable(), out)
        packet = json.loads(out)
        entries = packet["excluded_entries"]
        self.assertEqual(len(entries), packet["excluded"] + packet["coverage"]["partial_paths"])
        return {entry.pop("path"): entry for entry in entries}

    def test_list_gives_every_reason(self):
        subprocess.run(["git", "init", "-q", str(self.root)], check=True)
        (self.root / ".gitignore").write_text("ignored.txt\n")
        for folder in ("nested/.git", "vendor/inside", "ordinary"):
            (self.root / folder).mkdir(parents=True)
        for name in ("ignored.txt", "server.key", "ordinary/one.txt", "ordinary/visible.txt"):
            (self.root / name).write_text("plain\n")
        os.link(self.root / "ordinary/one.txt", self.root / "ordinary/two.txt")
        (self.root / "link").symlink_to("ordinary")
        os.mkfifo(self.root / "pipe")
        (self.root / "nul.dat").write_bytes(b"a\0b")
        (self.root / "latin.txt").write_bytes(b"caf\xe9\n")
        (self.root / "big.txt").write_bytes(b"a\n" * (2 * 1024 * 1024 + 1))
        (self.root / "long.txt").write_text("short\n\n" + "a" * 5000 + "\n")
        deep = self.root / "/".join("d" * 200 for _ in range(11))
        deep.mkdir(parents=True)
        with open(os.fsencode(self.root) + b"/odd\\\xff\n.txt", "w") as file:
            file.write("plain\n")
        found = self.listed()
        too_long = [path for path in found if len(path) > 2048]
        self.assertEqual([found.pop(path) for path in too_long], [{"directory": True, "reason": "path_too_long"}])
        folder = {"directory": True}
        self.assertEqual(found, {
            ".git": folder | {"reason": "hidden_name"},
            ".gitignore": {"reason": "hidden_name"},
            "vendor": folder | {"reason": "blocked_name"},
            "server.key": {"reason": "blocked_name"},
            "ignored.txt": {"reason": "gitignored"},
            "nested": folder | {"reason": "nested_repository"},
            "ordinary/one.txt": {"reason": "hard_link"},
            "ordinary/two.txt": {"reason": "hard_link"},
            "link": {"reason": "symlink"},
            "pipe": {"reason": "special_file"},
            "nul.dat": {"reason": "binary"},
            "latin.txt": {"reason": "not_utf8"},
            "big.txt": {"reason": "too_large"},
            "long.txt": {"reason": "long_line", "line": 3},
            "odd\\\\\\xff\n.txt": {"reason": "name_not_utf8", "path_escaped": True},
        })

    def test_list_gives_rule_and_line_but_no_value(self):
        body = DIGITS * 2
        samples = [
            ("private_key", ["-----" + "BEGIN PRIVATE " + "KEY-----", body[:40], "-----" + "END PRIVATE " + "KEY-----"]),
            ("aws_key", ["AK" + "IA" + "ABCDEFGHIJKLMNOP"]),
            ("github_token", ["gh" + "p_" + body[:36]]),
            ("api_key", ["s" + "k-" + body[:40]]),
            ("jwt", ["ey" + "J" + body[:20] + "." + body[:20] + "." + body[:20]]),
            ("url_password", ["postgres://" + "user:" + body[:12] + "@host/db"]),
            ("assigned_secret", [f'{PASS} = "{WORDS}"']),
            ("provider_token", ["glp" + "at-" + body[:20]]),
        ]
        for number, (rule, lines) in enumerate(samples):
            (self.root / f"{rule}.txt").write_text("\ufefffirst\n" + "neighbourword\n" * number + "\n".join(lines) + "\nafter\n")
        (self.root / "late.py").write_text(f'first\n{SECRET} := "{WORDS}"\n')
        expected = {f"{rule}.txt": {"reason": "secret", "rule": rule, "line": number + 2}
                    for number, (rule, _) in enumerate(samples)}
        expected["late.py"] = {"reason": "secret", "rule": "assigned_secret", "line": 2}
        self.assertEqual(self.listed(), expected)
        out = self.run_cli("status", "--excluded")
        for text in [WORDS, body[:12], "neighbourword", "user", "after", *(line for _, lines in samples for line in lines)]:
            self.assertNotIn(text, out)
        self.assertEqual(self.leftovers("neighbourword") + self.leftovers("provider_token.txt"), 0)

    def test_list_escapes_odd_names(self):
        names = ["bell\x07\x1b[31m.txt", "delete\x7f.txt", "c1\x9b.txt", "right\u202eleft.txt", 'quote"\\.txt',
                 "caf\u00e9 \U0001f331.txt"]
        for name in names:
            (self.root / name).write_text(f'{PASS} = "{WORDS}"\n')
        out = self.run_cli("status", "--excluded")
        self.assertTrue(out.isascii(), out)
        self.assertTrue(out.endswith("\n") and out[:-1].isprintable(), out)
        self.assertEqual(set(self.listed()), set(names))

    def test_only_status_lists_excluded_entries(self):
        (self.root / "hiddenfile.py").write_text(f'{PASS} = "{WORDS}"\n')
        (self.root / "plain.py").write_text("plain words\n")
        context = ("context", "--task", "plain", "--budget-bytes", "8192")
        self.run_cli("status", "--excluded")
        for command in (context, ("explore", *context[1:]), ("index",), ("status",),
                        ("context", "--task", "plain", "--compact", "--grouped")):
            out = self.run_cli(*command)
            self.assertNotIn("hiddenfile", out)
            self.assertNotIn("excluded_entries", out)
        for command in (context, ("explore", *context[1:]), ("index",), ("expand", "--handle", "x"), ("mcp",), ("inspect",)):
            result = subprocess.run([EXE, *command, "--root", str(self.root), "--state-dir", str(self.state), "--excluded"],
                                    stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('"invalid_arguments"', result.stderr)
        calls = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
                     "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}},
                 {"jsonrpc": "2.0", "method": "notifications/initialized"},
                 {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
                 {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {
                     "name": "context", "arguments": {"task": "plain", "budget": {"bytes": 8192}}}}]
        result = subprocess.run([EXE, "mcp", "--root", str(self.root), "--state-dir", str(self.state)], text=True,
                                input="".join(json.dumps(call) + "\n" for call in calls), capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("plain words", result.stdout)
        self.assertNotIn("hiddenfile", result.stdout)
        self.assertNotIn("excluded_entries", result.stdout)


if __name__ == "__main__":
    unittest.main()
