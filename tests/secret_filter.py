"""What the secret filter excludes, what it must leave alone, and that an excluded file leaves no text behind.

Every credential here is made up and put together at run time, so this file has none in it.
Set BRANCHLORE_PREVIOUS_EXE to an earlier build to run the test that shares a database with it.
"""
import json
import os
from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
